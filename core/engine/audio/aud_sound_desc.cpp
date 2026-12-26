#include <snk/audio/aud_sound_desc.h>
#include <snk/common/text_escape.h>
#include <cmath>
#include <cstddef>
#include <format>

namespace
{
	constexpr std::size_t k_max_reason_bytes = 400;

	std::optional<aud::sound_desc_problem> outside(std::string_view field, float value, float min, float max)
	{
		if (std::isfinite(value) && value >= min && value <= max) return std::nullopt;
		return aud::sound_desc_problem{ std::format("/{}", field), std::format("'{}' is {}: it may be {} to {}", field, value, min, max) };
	}
}

std::optional<aud::sound_desc_problem> aud::check_sound_desc(const sound_desc& sound, const res::tag& self)
{
	if (sound.clips.empty()) return sound_desc_problem{ "/clips", "'clips' names no file: write the .wav or .ogg the sound plays" };
	if (sound.clips.size() > k_max_sound_clips) {
		return sound_desc_problem{ "/clips", std::format("'clips' names {} files, at most {} are allowed", sound.clips.size(), k_max_sound_clips) };
	}
	for (std::size_t i = 0; i < sound.clips.size(); ++i) {
		const res::tag& clip = sound.clips[i];
		if (!clip.is_valid()) return sound_desc_problem{ std::format("/clips/{}", i), "a clip names no file" };
		if (const std::string why = res::reference_problem(clip, self.protocol()); !why.empty()) {
			return sound_desc_problem{ std::format("/clips/{}", i), text_escape::escaped_text(why, k_max_reason_bytes) };
		}
	}
	if (auto problem = outside("volume", sound.volume, 0.f, k_max_sound_volume)) return problem;
	if (auto problem = outside("pitch", sound.pitch, k_min_sound_pitch, k_max_sound_pitch)) return problem;
	if (auto problem = outside("volume_jitter", sound.volume_jitter, 0.f, 1.f)) return problem;
	if (auto problem = outside("pitch_jitter", sound.pitch_jitter, 0.f, 0.5f)) return problem;
	if (sound.max_instances < 1 || sound.max_instances > k_max_sound_instances) {
		return sound_desc_problem{ "/max_instances",
			std::format("'max_instances' is {}: it may be 1 to {}", sound.max_instances, k_max_sound_instances) };
	}
	return std::nullopt;
}
