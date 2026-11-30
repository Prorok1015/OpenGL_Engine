#pragma once
#include <cstddef>
#include <span>
#include <snk/common/snk_api.h>
#include <snk/scene/scn_timeline_desc.h>

// Sampling a timeline track (EPIC-83 section 5, #1472): pure functions over a track that passed timeline_problems.
namespace scn
{
	// The eased fraction of a segment for `u` in [0, 1] (clamped): step 0 (the left key holds), linear and slerp u, the CSS
	// curves ease_in (0.42, 0, 1, 1), ease_out (0, 0, 0.58, 1), ease_in_out (0.42, 0, 0.58, 1), and a bezier as CSS
	// cubic-bezier from (0, 0) to (1, 1).
	SNK_API float ease(const timeline_interp& interp, float u);

	// The i with times[i] <= t < times[i + 1]: 0 before the second key, the last index from the last key on. `hint` and
	// hint + 1 are tried first, so playing forward finds the segment at once; any other t is a binary search.
	SNK_API std::size_t find_segment(std::span<const float> times, float t, std::size_t hint);

	// The value of a numeric track at `t` into `out` (stride_of(track.type) floats): the first key before it, the last after
	// it, the left key of a step segment, else a lerp of each component by the eased fraction; a quat (w, x, y, z, and so
	// written) is slerped along the shorter arc and normalized. `hint` is the segment of the last call, updated.
	SNK_API void sample(const timeline_track& track, float t, std::span<float> out, std::size_t& hint);

	// The key whose value holds at `t` (bool, enum and tag tracks): the first before it, the last after it.
	SNK_API std::size_t step_index(const timeline_track& track, float t, std::size_t& hint);
}
