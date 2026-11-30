#pragma once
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
}
