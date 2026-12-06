#pragma once
#include <snk/common/snk_api.h>
#include <cstdint>
#include <span>
#include <vector>

namespace img {
	// Which row of a picture comes first in memory: a PNG file and a thumbnail have the top one first, a GL texture upload and
	// res::picture_resource the bottom one.
	enum class row_order : std::uint8_t { top_first, bottom_first };

	// `src` (width x height x channels, 1..4 channels, rows in `input` order) with its longest side at most `max_side`, the same
	// number of channels, rows in `output` order, written to `dst` (replaced) with its size in `out_width` x `out_height`. A box
	// filter by area: an output pixel is the rounded mean of the source pixels under it, each weighted by how much of it lies
	// under the output pixel (integers only), so a ratio that is not whole blends the pixels on a border instead of picking the
	// nearest one; a whole ratio is the plain mean of its block. Never larger than the picture (one that fits is copied). False,
	// with `dst` and the sizes untouched, for a zero side, 0 or more than 4 channels, `max_side` below 1, or a `src` shorter than
	// width x height x channels. The caller owns the result; nothing else is allocated; safe on any thread.
	SNK_API bool downscale_box(std::span<const unsigned char> src, int width, int height, int channels, row_order input, int max_side,
		row_order output, std::vector<unsigned char>& dst, int& out_width, int& out_height);
}
