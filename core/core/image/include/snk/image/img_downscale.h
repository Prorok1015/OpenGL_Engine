#pragma once
#include <snk/common/snk_api.h>
#include <cstdint>
#include <optional>
#include <vector>

namespace img {
	// Which row of a picture comes first in memory: a PNG file and a thumbnail have the top one first, a GL texture upload and
	// res::picture_resource the bottom one.
	enum class row_order : std::uint8_t { top_first, bottom_first };

	struct scaled_picture {
		int width = 0;
		int height = 0;
		int channels = 0;
		// width * height * channels, rows in the order the call asked for.
		std::vector<unsigned char> bytes;
	};

	// The picture `data` (width x height x channels, 1..4 channels, rows in `input` order) with its longest side at most
	// `max_side`, the same number of channels, rows in `output` order. A box filter: each output pixel is the rounded mean of the
	// block of source pixels it covers and every source pixel is counted once, so a ratio that is not whole averages blocks of
	// two sizes instead of picking the nearest pixel. Never larger than the picture (a picture that fits is copied). nullopt for
	// a null `data`, a zero side, 0 or more than 4 channels, or `max_side` below 1. No allocation but the result; safe on any thread.
	SNK_API std::optional<scaled_picture> downscale_box(const unsigned char* data, int width, int height, int channels,
		row_order input, int max_side, row_order output = row_order::top_first);
}
