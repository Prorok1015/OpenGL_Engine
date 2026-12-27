#pragma once
#include <snk/scene/scn_timeline_sample.h>
#include <cstddef>
#include <span>

namespace scn::detail {
	// Whether `track` has keys to sample: a time or more, and stride_of(type) numbers for each.
	bool has_samples(const timeline_track& track);

	// scn::interp_of without a copy: an interp carries the name it was written with.
	const timeline_interp& interp_at(const timeline_track& track, std::size_t segment);

	// scn::sample with its segment already found: `segment` is find_segment(track.times, t, ...), and the track has samples.
	void sample_segment(const timeline_track& track, float t, std::size_t segment, std::span<float> out);
}
