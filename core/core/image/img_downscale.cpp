#include <snk/image/img_downscale.h>
#include <algorithm>
#include <array>
#include <cstddef>

namespace {

	// The side of the result: the picture itself when it fits, else scaled to `max_side` on its longest side (at least one pixel).
	int scaled_side(int side, int longest, int max_side)
	{
		return longest <= max_side ? side : (std::max)(1, static_cast<int>(static_cast<long long>(side) * max_side / longest));
	}

	// The part of source pixel `index` (out_size units wide) that lies under output pixel `out_index` (src_size units wide): both
	// sides are counted in the same units, so the weights of one output pixel add up to src_size.
	unsigned long long overlap(unsigned long long index, unsigned long long out_index, unsigned long long src_size, unsigned long long out_size)
	{
		const unsigned long long begin = (std::max)(index * out_size, out_index * src_size);
		const unsigned long long end = (std::min)((index + 1) * out_size, (out_index + 1) * src_size);
		return end - begin;
	}

}

bool img::downscale_box(std::span<const unsigned char> src, int width, int height, int channels, row_order input, int max_side,
	row_order output, std::vector<unsigned char>& dst, int& out_width, int& out_height)
{
	if (width <= 0 || height <= 0 || channels < 1 || channels > 4 || max_side <= 0) return false;
	const auto channel_count = static_cast<std::size_t>(channels);
	if (src.size() < static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * channel_count) return false;

	const int longest = (std::max)(width, height);
	const int out_w = scaled_side(width, longest, max_side);
	const int out_h = scaled_side(height, longest, max_side);
	std::vector<unsigned char> result(static_cast<std::size_t>(out_w) * static_cast<std::size_t>(out_h) * channel_count, 0);

	const auto source_width = static_cast<unsigned long long>(width);
	const auto source_height = static_cast<unsigned long long>(height);
	const auto target_width = static_cast<unsigned long long>(out_w);
	const auto target_height = static_cast<unsigned long long>(out_h);
	const unsigned long long total = source_width * source_height;

	for (int y = 0; y < out_h; ++y) {
		const auto top_a = static_cast<unsigned long long>(y) * source_height / target_height;
		const auto top_b = ((static_cast<unsigned long long>(y) + 1) * source_height - 1) / target_height;
		const int out_row = output == row_order::bottom_first ? out_h - 1 - y : y;
		for (int x = 0; x < out_w; ++x) {
			const auto left_a = static_cast<unsigned long long>(x) * source_width / target_width;
			const auto left_b = ((static_cast<unsigned long long>(x) + 1) * source_width - 1) / target_width;
			std::array<unsigned long long, 4> sum{};
			for (unsigned long long sy = top_a; sy <= top_b; ++sy) {
				const unsigned long long weight_y = overlap(sy, static_cast<unsigned long long>(y), source_height, target_height);
				const auto row = input == row_order::bottom_first ? source_height - 1 - sy : sy;
				for (unsigned long long sx = left_a; sx <= left_b; ++sx) {
					const unsigned long long weight = weight_y * overlap(sx, static_cast<unsigned long long>(x), source_width, target_width);
					const unsigned char* pixel = src.data() + (static_cast<std::size_t>(row) * static_cast<std::size_t>(width) + static_cast<std::size_t>(sx)) * channel_count;
					for (std::size_t k = 0; k < channel_count; ++k) sum[k] += weight * pixel[k];
				}
			}
			unsigned char* target = result.data() + (static_cast<std::size_t>(out_row) * static_cast<std::size_t>(out_w) + static_cast<std::size_t>(x)) * channel_count;
			for (std::size_t k = 0; k < channel_count; ++k) target[k] = static_cast<unsigned char>((sum[k] + total / 2) / total);
		}
	}
	dst = std::move(result);
	out_width = out_w;
	out_height = out_h;
	return true;
}
