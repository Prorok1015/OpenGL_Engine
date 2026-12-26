#pragma once
#include <snk/audio/aud_sound_file.h>
#include <functional>
#include <optional>
#include <string>

namespace aud
{
	sound_open_result open_wav(file_bytes file, const sound_limits& limits);
	sound_open_result open_vorbis(file_bytes file, const sound_limits& limits, const std::function<bool()>& stopped);

	// Why a sound of this shape is refused, or nothing.
	std::optional<std::string> shape_problem(std::uint64_t channels, std::uint64_t sample_rate, const sound_limits& limits);
	std::optional<std::string> length_problem(std::uint64_t frames, std::uint32_t sample_rate, const sound_limits& limits);

	// A NaN is silence.
	std::int16_t sample_from_float(float value);
}
