#include "aud_sound_reader.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <format>
#include <string_view>
#include <utility>

namespace
{
	bool starts_with(const std::vector<std::byte>& file, std::string_view text)
	{
		return file.size() >= text.size() && std::memcmp(file.data(), text.data(), text.size()) == 0;
	}
}

aud::sound_reader::~sound_reader() = default;

std::optional<std::string> aud::shape_problem(std::uint64_t channels, std::uint64_t sample_rate, const sound_limits& limits)
{
	if (channels < 1 || channels > 2) return std::format("it has {} channels, a sound has 1 or 2", channels);
	if (sample_rate == 0 || sample_rate < limits.min_sample_rate || sample_rate > limits.max_sample_rate) {
		return std::format("its sample rate is {} Hz, it may be {} to {} Hz", sample_rate, limits.min_sample_rate, limits.max_sample_rate);
	}
	return std::nullopt;
}

std::optional<std::string> aud::length_problem(std::uint64_t frames, std::uint32_t sample_rate, const sound_limits& limits)
{
	if (frames == 0) return "it holds no sound";
	if (frames / sample_rate >= limits.max_seconds) return std::format("it is longer than {} s", limits.max_seconds);
	return std::nullopt;
}

std::int16_t aud::sample_from_float(float value)
{
	if (std::isnan(value)) return 0;
	return static_cast<std::int16_t>(std::lround(std::clamp(value * 32768.f, -32768.f, 32767.f)));
}

aud::sound_open_result aud::open_sound(file_bytes file, const sound_limits& limits, const std::function<bool()>& stopped)
{
	if (!file || file->empty()) return { nullptr, "the file is empty" };
	if (file->size() > limits.max_file_bytes) {
		return { nullptr, std::format("the file is {} bytes, a sound may have at most {}", file->size(), limits.max_file_bytes) };
	}
	if (starts_with(*file, "RIFF")) return open_wav(std::move(file), limits);
	if (starts_with(*file, "OggS")) return open_vorbis(std::move(file), limits, stopped);
	return { nullptr, "it is neither a WAV nor an OGG file; convert it to OGG (Vorbis)" };
}

aud::sound_decode_result aud::decode_sound(file_bytes file, std::size_t max_pcm_bytes, const sound_limits& limits)
{
	sound_open_result opened = open_sound(std::move(file), limits);
	if (!opened.reader) return { nullptr, std::move(opened.error) };
	sound_reader& reader = *opened.reader;
	const sound_info info = reader.info();

	const std::size_t max_samples = max_pcm_bytes / sizeof(std::int16_t);
	const auto too_large = [max_pcm_bytes] {
		return sound_decode_result{ nullptr, std::format("it takes more than {} bytes in memory", max_pcm_bytes) };
	};
	if (info.frames > max_samples / info.channels) return too_large();

	auto pcm = std::make_shared<pcm_buffer>();
	pcm->channels = info.channels;
	pcm->sample_rate = info.sample_rate;
	pcm->samples.reserve(static_cast<std::size_t>(info.frames) * info.channels);
	std::array<std::int16_t, 8192> block;
	while (const std::size_t frames = reader.read(block)) {
		const std::size_t samples = frames * info.channels;
		if (samples > max_samples - pcm->samples.size()) return too_large();
		pcm->samples.insert(pcm->samples.end(), block.begin(), block.begin() + static_cast<std::ptrdiff_t>(samples));
	}
	if (pcm->samples.empty()) return { nullptr, "none of it could be decoded", true };
	return { std::move(pcm), {}, reader.damaged() };
}
