#include "aud_sound_reader.h"
#include <algorithm>
#include <bit>
#include <cstring>
#include <format>
#include <string_view>
#include <utility>

namespace
{
	enum class sample_format { u8, s16, s24, s32, f32 };

	struct wav_layout
	{
		aud::sound_info info;
		sample_format format = sample_format::s16;
		std::size_t sample_bytes = 0;
		std::size_t data_offset = 0;
		bool cut_off = false;
	};

	std::uint32_t little_endian(std::span<const std::byte> bytes)
	{
		std::uint32_t value = 0;
		for (std::size_t i = 0; i < bytes.size(); ++i) value |= std::to_integer<std::uint32_t>(bytes[i]) << (8 * i);
		return value;
	}

	bool is_id(std::span<const std::byte> bytes, std::string_view id)
	{
		return std::memcmp(bytes.data(), id.data(), id.size()) == 0;
	}

	std::int16_t decode_sample(std::span<const std::byte> bytes, sample_format format)
	{
		const std::uint32_t raw = little_endian(bytes);
		switch (format) {
		case sample_format::u8: return static_cast<std::int16_t>((static_cast<int>(raw) - 128) * 256);
		case sample_format::s16: return static_cast<std::int16_t>(static_cast<std::uint16_t>(raw));
		case sample_format::s24: return static_cast<std::int16_t>(static_cast<std::uint16_t>(raw >> 8));
		case sample_format::s32: return static_cast<std::int16_t>(static_cast<std::uint16_t>(raw >> 16));
		case sample_format::f32: return aud::sample_from_float(std::bit_cast<float>(raw));
		}
		return 0;
	}

	// The layout of the file, or why it is refused in `error`.
	wav_layout parse(std::span<const std::byte> file, const aud::sound_limits& limits, std::string& error)
	{
		constexpr std::size_t k_riff_header = 12;
		constexpr std::size_t k_chunk_header = 8;
		constexpr std::uint32_t k_pcm = 1;
		constexpr std::uint32_t k_float = 3;
		constexpr std::uint32_t k_extensible = 0xFFFE;

		wav_layout layout;
		if (file.size() < k_riff_header || !is_id(file.subspan(8, 4), "WAVE")) {
			error = "it is a RIFF file, but not a WAV";
			return layout;
		}
		bool has_format = false;
		std::size_t at = k_riff_header;
		while (file.size() - at >= k_chunk_header) {
			const auto id = file.subspan(at, 4);
			const std::size_t claimed = little_endian(file.subspan(at + 4, 4));
			at += k_chunk_header;
			const std::size_t size = std::min(claimed, file.size() - at);
			const auto chunk = file.subspan(at, size);

			if (is_id(id, "fmt ")) {
				if (size < 16) {
					error = "its format chunk is cut off";
					return layout;
				}
				std::uint32_t encoding = little_endian(chunk.subspan(0, 2));
				const std::uint32_t channels = little_endian(chunk.subspan(2, 2));
				const std::uint32_t sample_rate = little_endian(chunk.subspan(4, 4));
				const std::uint32_t frame_bytes = little_endian(chunk.subspan(12, 2));
				const std::uint32_t bits = little_endian(chunk.subspan(14, 2));
				// The encoding is then the first two bytes of the sub-format's GUID.
				if (encoding == k_extensible && size >= 26) encoding = little_endian(chunk.subspan(24, 2));

				if (encoding == k_pcm && bits == 8) layout.format = sample_format::u8;
				else if (encoding == k_pcm && bits == 16) layout.format = sample_format::s16;
				else if (encoding == k_pcm && bits == 24) layout.format = sample_format::s24;
				else if (encoding == k_pcm && bits == 32) layout.format = sample_format::s32;
				else if (encoding == k_float && bits == 32) layout.format = sample_format::f32;
				else {
					error = std::format("its samples are of a kind the engine does not read (encoding {}, {} bits)", encoding, bits);
					return layout;
				}
				if (auto problem = aud::shape_problem(channels, sample_rate, limits)) {
					error = std::move(*problem);
					return layout;
				}
				layout.sample_bytes = bits / 8;
				if (frame_bytes != channels * layout.sample_bytes) {
					error = std::format("its format chunk contradicts itself: a frame of {} bytes", frame_bytes);
					return layout;
				}
				layout.info.channels = channels;
				layout.info.sample_rate = sample_rate;
				has_format = true;
			} else if (is_id(id, "data")) {
				if (!has_format) {
					error = "its samples come before their format";
					return layout;
				}
				layout.data_offset = at;
				layout.info.frames = size / (layout.sample_bytes * layout.info.channels);
				layout.cut_off = size < claimed;
				if (auto problem = aud::length_problem(layout.info.frames, layout.info.sample_rate, limits)) error = std::move(*problem);
				return layout;
			}
			// A chunk of an odd size is followed by one byte of padding.
			at += std::min(size + size % 2, file.size() - at);
		}
		error = has_format ? "it has no samples" : "it has no format";
		return layout;
	}

	class wav_reader final : public aud::sound_reader
	{
	public:
		wav_reader(aud::file_bytes file, const wav_layout& layout) : m_file(std::move(file)), m_layout(layout) {}

		const aud::sound_info& info() const override { return m_layout.info; }
		void rewind() override { m_next_frame = 0; }
		bool damaged() const override { return m_layout.cut_off; }

		std::size_t read(std::span<std::int16_t> out) override
		{
			const std::size_t channels = m_layout.info.channels;
			const auto left = static_cast<std::size_t>(m_layout.info.frames) - m_next_frame;
			const std::size_t frames = std::min(out.size() / channels, left);
			const std::size_t bytes = m_layout.sample_bytes;
			const auto source = std::span{ *m_file }.subspan(m_layout.data_offset + m_next_frame * channels * bytes, frames * channels * bytes);
			for (std::size_t i = 0; i < frames * channels; ++i) {
				out[i] = decode_sample(source.subspan(i * bytes, bytes), m_layout.format);
			}
			m_next_frame += frames;
			return frames;
		}

	private:
		aud::file_bytes m_file;
		wav_layout m_layout;
		std::size_t m_next_frame = 0;
	};
}

aud::sound_open_result aud::open_wav(file_bytes file, const sound_limits& limits)
{
	std::string error;
	const wav_layout layout = parse(*file, limits, error);
	if (!error.empty()) return { nullptr, std::move(error) };
	return { std::make_unique<wav_reader>(std::move(file), layout), {} };
}
