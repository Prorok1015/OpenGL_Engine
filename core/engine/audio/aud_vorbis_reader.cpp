#include "aud_sound_reader.h"
#include <vorbis/codec.h>
#include <algorithm>
#include <bit>
#include <cstring>
#include <format>
#include <functional>
#include <optional>
#include <utility>

namespace
{
	// Bits of a Vorbis header, the lowest of a byte first. Past the end everything reads as 0 and `ended` is set.
	class bit_reader
	{
	public:
		explicit bit_reader(std::span<const std::byte> bytes) : m_bytes(bytes) {}

		std::uint32_t read(std::uint32_t count)
		{
			if (count > left()) {
				m_ended = true;
				return 0;
			}
			std::uint32_t value = 0;
			for (std::uint32_t i = 0; i < count; ++i, ++m_at) {
				const auto byte = std::to_integer<std::uint32_t>(m_bytes[static_cast<std::size_t>(m_at / 8)]);
				value |= ((byte >> (m_at % 8)) & 1u) << i;
			}
			return value;
		}
		void skip(std::uint64_t count)
		{
			if (count > left()) m_ended = true;
			else m_at += count;
		}
		bool ended() const { return m_ended; }

	private:
		std::uint64_t left() const { return std::uint64_t{ m_bytes.size() } * 8 - m_at; }

		std::span<const std::byte> m_bytes;
		std::uint64_t m_at = 0;
		bool m_ended = false;
	};

	// The most values a side of a lookup table of type 1 may have: the greatest n with n^dimensions <= entries.
	std::uint64_t lookup_side(std::uint64_t entries, std::uint32_t dimensions)
	{
		if (dimensions == 0 || entries == 0) return 0;
		if (dimensions == 1) return entries;
		const auto fits = [&](std::uint64_t side) {
			std::uint64_t power = 1;
			for (std::uint32_t i = 0; i < dimensions && side > 1; ++i) {
				power *= side;
				if (power > entries) return false;
			}
			return true;
		};
		std::uint64_t side = 1;
		while (fits(side + 1)) ++side;
		return side;
	}

	// Walks the codebooks of a setup header as libvorbis will, but allocates nothing for them: libvorbis makes tables of the size
	// a book claims. What is broken otherwise is left to libvorbis, which checks it.
	std::string codebook_problem(std::span<const std::byte> setup, const aud::sound_limits& limits)
	{
		constexpr std::uint32_t k_packet_header_bits = 7 * 8;
		constexpr std::uint32_t k_sync = 0x564342;
		bit_reader bits{ setup };
		bits.skip(k_packet_header_bits);
		const std::uint32_t books = bits.read(8) + 1;
		std::uint64_t all_entries = 0;
		std::uint64_t all_values = 0;
		for (std::uint32_t book = 0; book < books; ++book) {
			if (bits.read(24) != k_sync) return "its codebooks are damaged";
			const std::uint32_t dimensions = bits.read(16);
			const std::uint32_t entries = bits.read(24);
			all_entries += entries;
			if (all_entries > limits.max_codebook_entries) {
				return std::format("its codebooks have more than {} entries", limits.max_codebook_entries);
			}
			if (bits.read(1) != 0) {
				bits.skip(5);
				for (std::uint32_t entry = 0; entry < entries && !bits.ended();) {
					entry += bits.read(static_cast<std::uint32_t>(std::bit_width(entries - entry)));
				}
			} else if (bits.read(1) != 0) {
				for (std::uint32_t entry = 0; entry < entries && !bits.ended(); ++entry) {
					if (bits.read(1) != 0) bits.skip(5);
				}
			} else {
				bits.skip(std::uint64_t{ entries } * 5);
			}
			if (const std::uint32_t lookup = bits.read(4); lookup == 1 || lookup == 2) {
				all_values += std::uint64_t{ entries } * dimensions;
				if (all_values > limits.max_codebook_values) {
					return std::format("its codebooks have more than {} values", limits.max_codebook_values);
				}
				bits.skip(64);
				const std::uint64_t value_bits = bits.read(4) + 1;
				bits.skip(1);
				bits.skip(value_bits * (lookup == 1 ? lookup_side(entries, dimensions) : std::uint64_t{ entries } * dimensions));
			}
			if (bits.ended()) return "its codebooks are cut off";
		}
		return {};
	}

	std::string comment_problem(std::span<const std::byte> comment, const aud::sound_limits& limits)
	{
		constexpr std::uint32_t k_packet_header_bits = 7 * 8;
		bit_reader bits{ comment };
		bits.skip(k_packet_header_bits);
		const std::uint32_t vendor_bytes = bits.read(32);
		bits.skip(std::uint64_t{ vendor_bytes } * 8);
		if (bits.read(32) > limits.max_comments) return std::format("it has more than {} comments", limits.max_comments);
		return bits.ended() ? "its comment header is cut off" : std::string{};
	}

	std::span<const std::byte> bytes_of(const ogg_packet& packet)
	{
		return { reinterpret_cast<const std::byte*>(packet.packet), static_cast<std::size_t>(packet.bytes) };
	}

	// The first logical stream of the file, which must be Vorbis; a stream after it or beside it is left out.
	class vorbis_reader final : public aud::sound_reader
	{
	public:
		explicit vorbis_reader(aud::file_bytes file) : m_file(std::move(file))
		{
			ogg_sync_init(&m_pages);
			vorbis_info_init(&m_vorbis);
			vorbis_comment_init(&m_comment);
		}
		~vorbis_reader() override
		{
			if (m_has_block) vorbis_block_clear(&m_block);
			if (m_has_synthesis) vorbis_dsp_clear(&m_synthesis);
			vorbis_comment_clear(&m_comment);
			vorbis_info_clear(&m_vorbis);
			if (m_has_stream) ogg_stream_clear(&m_stream);
			ogg_sync_clear(&m_pages);
		}
		vorbis_reader(const vorbis_reader&) = delete;
		vorbis_reader& operator=(const vorbis_reader&) = delete;

		// Why the file is refused; empty: ready to read.
		std::string open(const aud::sound_limits& limits, const std::function<bool()>& stopped)
		{
			m_max_resyncs = limits.max_resyncs;
			m_stopped = stopped;
			std::string problem = read_headers(limits);
			m_stopped = nullptr;
			if (m_given_up == give_up::too_damaged) return "it is too damaged";
			if (m_given_up == give_up::stopped) return "its reading was stopped";
			return problem;
		}

		const aud::sound_info& info() const override { return m_info; }
		bool damaged() const override { return m_damaged; }

		void rewind() override
		{
			vorbis_synthesis_restart(&m_synthesis);
			start_over();
			m_frames_read = 0;
		}

		std::size_t read(std::span<std::int16_t> out) override
		{
			const std::size_t channels = m_info.channels;
			const std::size_t wanted = out.size() / channels;
			std::size_t frames = 0;
			while (frames < wanted && m_frames_read < m_info.frames) {
				float** pcm = nullptr;
				const int ready = vorbis_synthesis_pcmout(&m_synthesis, &pcm);
				if (ready <= 0) {
					if (!decode_packet()) break;
					continue;
				}
				const auto taken = static_cast<std::size_t>(std::min<std::uint64_t>(
					{ static_cast<std::uint64_t>(ready), wanted - frames, m_info.frames - m_frames_read }));
				for (std::size_t frame = 0; frame < taken; ++frame) {
					for (std::size_t channel = 0; channel < channels; ++channel) {
						out[(frames + frame) * channels + channel] = aud::sample_from_float(pcm[channel][frame]);
					}
				}
				vorbis_synthesis_read(&m_synthesis, static_cast<int>(taken));
				frames += taken;
				m_frames_read += taken;
			}
			return frames;
		}

	private:
		static constexpr int k_header_packets = 3;

		enum class give_up { no, too_damaged, stopped };

		std::string read_headers(const aud::sound_limits& limits)
		{
			ogg_packet packet;
			if (!next_packet(packet) || vorbis_synthesis_idheader(&packet) != 1
				|| vorbis_synthesis_headerin(&m_vorbis, &m_comment, &packet) != 0) {
				return "it is an OGG file, but not Vorbis";
			}
			const auto channels = static_cast<std::uint64_t>(std::max(m_vorbis.channels, 0));
			const auto sample_rate = static_cast<std::uint64_t>(std::max(m_vorbis.rate, 0l));
			if (auto problem = aud::shape_problem(channels, sample_rate, limits)) return std::move(*problem);
			m_info.channels = static_cast<std::uint32_t>(channels);
			m_info.sample_rate = static_cast<std::uint32_t>(sample_rate);

			if (!next_packet(packet)) return "its comment header is damaged";
			if (std::string problem = comment_problem(bytes_of(packet), limits); !problem.empty()) return problem;
			if (vorbis_synthesis_headerin(&m_vorbis, &m_comment, &packet) != 0) return "its comment header is damaged";
			if (!next_packet(packet)) return "its setup header is damaged";
			if (std::string problem = codebook_problem(bytes_of(packet), limits); !problem.empty()) return problem;
			if (vorbis_synthesis_headerin(&m_vorbis, &m_comment, &packet) != 0) return "its setup header is damaged";
			// Nobody reads them.
			vorbis_comment_clear(&m_comment);

			m_info.frames = count_frames();
			if (auto problem = aud::length_problem(m_info.frames, m_info.sample_rate, limits)) return std::move(*problem);

			if (vorbis_synthesis_init(&m_synthesis, &m_vorbis) != 0) return "its codebooks are damaged";
			m_has_synthesis = true;
			if (vorbis_block_init(&m_synthesis, &m_block) != 0) return "there is no memory to decode it";
			m_has_block = true;
			rewind();
			return {};
		}

		void start_over()
		{
			ogg_sync_reset(&m_pages);
			if (m_has_stream) ogg_stream_reset(&m_stream);
			m_file_at = 0;
			m_resyncs = 0;
			m_stream_ended = false;
			ogg_packet header;
			for (int i = 0; i < k_header_packets; ++i) next_packet(header);
		}

		// By the block sizes the packets name; nothing is decoded. The first position the stream names may cut its start (a file
		// cut out of a longer one), the last one cuts the end of the last block, both by the rules of vorbis_synthesis_blockin.
		std::uint64_t count_frames()
		{
			start_over();
			std::int64_t frames = 0;
			std::optional<std::int64_t> position;
			long previous = 0;
			ogg_packet packet;
			while (next_packet(packet)) {
				const long block = vorbis_packet_blocksize(&m_vorbis, &packet);
				if (block <= 0) continue;
				const std::int64_t added = previous == 0 ? 0 : previous / 4 + block / 4;
				previous = block;
				frames += added;
				if (position) *position += added;
				if (packet.granulepos == -1) continue;
				const std::int64_t reached = position.value_or(frames);
				if (reached > packet.granulepos && (packet.e_o_s || !position)) {
					frames -= std::min(reached - packet.granulepos, added);
				}
				position = packet.granulepos;
			}
			return static_cast<std::uint64_t>(frames);
		}

		bool decode_packet()
		{
			ogg_packet packet;
			if (!next_packet(packet)) return false;
			if (vorbis_synthesis(&m_block, &packet) == 0) vorbis_synthesis_blockin(&m_synthesis, &m_block);
			else m_damaged = true;
			return true;
		}

		bool next_packet(ogg_packet& packet)
		{
			while (true) {
				if (m_has_stream) {
					const int got = ogg_stream_packetout(&m_stream, &packet);
					if (got == 1) {
						drop_impossible_position(packet);
						return true;
					}
					if (got < 0) {
						m_damaged = true;
						continue;
					}
				}
				if (m_stream_ended || !next_page()) return false;
			}
		}

		// libvorbis adds to a position and subtracts it unchecked: one that no sound reaches would overflow there.
		void drop_impossible_position(ogg_packet& packet)
		{
			constexpr std::int64_t k_unknown = -1;
			constexpr std::int64_t k_farthest = std::int64_t{ 1 } << 60;
			if (packet.granulepos == k_unknown || (packet.granulepos >= 0 && packet.granulepos <= k_farthest)) return;
			packet.granulepos = k_unknown;
			m_damaged = true;
		}

		// Gives the next page of the stream to it; false at the end of the file.
		bool next_page()
		{
			while (m_given_up == give_up::no) {
				if (m_stopped && m_stopped()) {
					m_given_up = give_up::stopped;
					break;
				}
				ogg_page page;
				// Not ogg_sync_pageout: it looks for the next page of a broken file without an end to it.
				const long got = ogg_sync_pageseek(&m_pages, &page);
				if (got < 0) {
					m_damaged = true;
					if (++m_resyncs > m_max_resyncs) m_given_up = give_up::too_damaged;
					continue;
				}
				if (got == 0) {
					if (!feed()) return false;
					continue;
				}
				if (!m_has_stream) {
					if (ogg_stream_init(&m_stream, ogg_page_serialno(&page)) != 0) return false;
					m_has_stream = true;
				}
				if (ogg_page_serialno(&page) != m_stream.serialno) continue;
				if (ogg_stream_pagein(&m_stream, &page) != 0) m_damaged = true;
				m_stream_ended = ogg_page_eos(&page) != 0;
				return true;
			}
			return false;
		}

		bool feed()
		{
			constexpr std::size_t k_block_bytes = 16 * 1024;
			const std::size_t bytes = std::min(k_block_bytes, m_file->size() - m_file_at);
			if (bytes == 0) return false;
			char* buffer = ogg_sync_buffer(&m_pages, static_cast<long>(bytes));
			if (!buffer) return false;
			std::memcpy(buffer, m_file->data() + m_file_at, bytes);
			ogg_sync_wrote(&m_pages, static_cast<long>(bytes));
			m_file_at += bytes;
			return true;
		}

		aud::file_bytes m_file;
		std::size_t m_file_at = 0;
		aud::sound_info m_info;
		std::uint64_t m_frames_read = 0;
		std::uint32_t m_resyncs = 0;
		std::uint32_t m_max_resyncs = 0;
		give_up m_given_up = give_up::no;
		// Only while open() runs.
		std::function<bool()> m_stopped;
		bool m_damaged = false;
		bool m_stream_ended = false;

		ogg_sync_state m_pages{};
		ogg_stream_state m_stream{};
		vorbis_info m_vorbis{};
		vorbis_comment m_comment{};
		vorbis_dsp_state m_synthesis{};
		vorbis_block m_block{};
		bool m_has_stream = false;
		bool m_has_synthesis = false;
		bool m_has_block = false;
	};
}

aud::sound_open_result aud::open_vorbis(file_bytes file, const sound_limits& limits, const std::function<bool()>& stopped)
{
	auto reader = std::make_unique<vorbis_reader>(std::move(file));
	if (std::string error = reader->open(limits, stopped); !error.empty()) return { nullptr, std::move(error) };
	return { std::move(reader), {} };
}
