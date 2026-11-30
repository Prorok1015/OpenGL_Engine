#pragma once
#include <algorithm>
#include <cmath>
#include <cstddef>

// The limits of one .anim.desc (EPIC-83 section 5), in a header of their own: the model decoder, which links no scene,
// converts skeletal clips against them (scn_clip_timeline.h, #1474).
namespace scn
{
	// Past any of them the load is refused. Every list of a track (times, tags, enums, interp, target) holds at most
	// k_timeline_max_keys entries, its values four numbers per key.
	inline constexpr std::size_t k_timeline_max_keys = 65536;
	inline constexpr std::size_t k_timeline_max_values = 4 * k_timeline_max_keys;
	inline constexpr std::size_t k_timeline_max_tracks = 4096;
	inline constexpr std::size_t k_timeline_max_events = 4096;

	// A quat key below this squared length is no rotation.
	inline constexpr float k_timeline_min_quat_length_squared = 1.0e-12f;

	// The squared length of a quat key (four floats), scaled by its largest component so that keys near 1e20 neither
	// overflow the square nor pass as length 0: 0 for a zero key, not finite for one too long. The load of a .anim.desc and
	// the conversion of skeletal clips (#1474) judge a key by it alike.
	inline float quat_key_length_squared(const float* q) noexcept
	{
		const float largest = (std::max)({ std::fabs(q[0]), std::fabs(q[1]), std::fabs(q[2]), std::fabs(q[3]) });
		if (!(largest > 0.0f)) return 0.0f;
		float squared = 0.0f;
		for (std::size_t k = 0; k < 4; ++k) squared += (q[k] / largest) * (q[k] / largest);
		return squared * largest * largest;
	}

}
