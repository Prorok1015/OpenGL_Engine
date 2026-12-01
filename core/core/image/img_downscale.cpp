#include <snk/image/img_downscale.h>
#include <algorithm>
#include <array>
#include <cstddef>

std::optional<img::scaled_picture> img::downscale_box(const unsigned char* data, int width, int height, int channels,
	row_order input, int max_side, row_order output)
{
	if (!data || width <= 0 || height <= 0 || channels < 1 || channels > 4 || max_side <= 0) {
		return std::nullopt;
	}
	const int longest = (std::max)(width, height);
	const int out_w = longest <= max_side ? width : (std::max)(1, static_cast<int>(static_cast<long long>(width) * max_side / longest));
	const int out_h = longest <= max_side ? height : (std::max)(1, static_cast<int>(static_cast<long long>(height) * max_side / longest));
	const auto channel_count = static_cast<std::size_t>(channels);

	scaled_picture out;
	out.width = out_w;
	out.height = out_h;
	out.channels = channels;
	out.bytes.assign(static_cast<std::size_t>(out_w) * static_cast<std::size_t>(out_h) * channel_count, 0);

	for (int y = 0; y < out_h; ++y) {
		// The rows of the picture this output row covers, counted from the top of the picture.
		const int top_a = static_cast<int>(static_cast<long long>(y) * height / out_h);
		const int top_b = (std::max)(top_a + 1, static_cast<int>(static_cast<long long>(y + 1) * height / out_h));
		const int out_row = output == row_order::bottom_first ? out_h - 1 - y : y;
		for (int x = 0; x < out_w; ++x) {
			const int left_a = static_cast<int>(static_cast<long long>(x) * width / out_w);
			const int left_b = (std::max)(left_a + 1, static_cast<int>(static_cast<long long>(x + 1) * width / out_w));
			std::array<unsigned long long, 4> sum{};
			unsigned long long count = 0;
			for (int sy = top_a; sy < top_b && sy < height; ++sy) {
				const int row = input == row_order::bottom_first ? height - 1 - sy : sy;
				for (int sx = left_a; sx < left_b && sx < width; ++sx) {
					const unsigned char* pixel = data + (static_cast<std::size_t>(row) * static_cast<std::size_t>(width) + static_cast<std::size_t>(sx)) * channel_count;
					for (std::size_t k = 0; k < channel_count; ++k) sum[k] += pixel[k];
					++count;
				}
			}
			unsigned char* target = out.bytes.data() + (static_cast<std::size_t>(out_row) * static_cast<std::size_t>(out_w) + static_cast<std::size_t>(x)) * channel_count;
			for (std::size_t k = 0; k < channel_count; ++k) {
				target[k] = count ? static_cast<unsigned char>((sum[k] + count / 2) / count) : 0;
			}
		}
	}
	return out;
}
