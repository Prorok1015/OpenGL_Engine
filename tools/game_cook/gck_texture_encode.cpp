#include "gck_texture_encode.h"
#include <snk/image/img_image.h>
#include <snk/resource/res_image_format.h>
#include <bc7decomp.h>
#include <bc7enc.h>
#include <rgbcx.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <limits>
#include <thread>
#include <utility>

namespace
{
	constexpr std::uint32_t k_least_side = 16;
	constexpr std::size_t k_block_bytes = 16;
	constexpr std::uint32_t k_mode_1 = 1u << 1;
	constexpr std::uint32_t k_mode_5 = 1u << 5;
	// Below this blue a normal points into the surface; a little under the middle is rounding.
	constexpr std::uint8_t k_least_normal_blue = 120;

	using block_pixels = std::array<std::uint8_t, 64>;

	bc7enc_compress_block_params bc7_params()
	{
		bc7enc_compress_block_params params;
		bc7enc_compress_block_params_init(&params);
		// Equal weights: the pictures are data as often as colours. 64 partitions give 0.1 dB more and take half as long again.
		bc7enc_compress_block_params_init_linear_weights(&params);
		params.m_max_partitions = 16;
		return params;
	}

	void init_encoders()
	{
		static const bool ready = [] {
			bc7enc_compress_block_init();
			rgbcx::init();
			return true;
		}();
		static_cast<void>(ready);
	}

	// The squared error of the colours of `block`, or none when its alpha is not `alpha` everywhere.
	std::uint64_t error_of(const std::byte* block, const block_pixels& pixels, std::uint8_t alpha)
	{
		std::array<bc7decomp::color_rgba, 16> decoded;
		if (!bc7decomp::unpack_bc7(block, decoded.data())) return std::numeric_limits<std::uint64_t>::max();
		std::uint64_t error = 0;
		for (std::size_t i = 0; i < decoded.size(); ++i) {
			if (decoded[i].m_comps[3] != alpha) return std::numeric_limits<std::uint64_t>::max();
			for (std::size_t c = 0; c < 3; ++c) {
				const int off = static_cast<int>(decoded[i].m_comps[c]) - static_cast<int>(pixels[i * 4 + c]);
				error += static_cast<std::uint64_t>(off * off);
			}
		}
		return error;
	}

	// The encoder writes most opaque blocks with an alpha of 254, which lets what is behind them through. A block of one alpha
	// keeps it exactly here: modes 1 and 5 can, at the cost of about 1 dB of colour in such blocks.
	void encode_bc7(const block_pixels& pixels, std::byte* out)
	{
		static const bc7enc_compress_block_params any_mode = bc7_params();
		bc7enc_compress_block(out, pixels.data(), &any_mode);
		const std::uint8_t alpha = pixels[3];
		for (std::size_t i = 1; i < 16; ++i) {
			if (pixels[i * 4 + 3] != alpha) return;
		}
		if (error_of(out, pixels, alpha) != std::numeric_limits<std::uint64_t>::max()) return;

		bc7enc_compress_block_params exact = any_mode;
		exact.m_mode_mask = k_mode_5;
		exact.m_force_alpha = true;
		bc7enc_compress_block(out, pixels.data(), &exact);
		if (alpha != 255) return;
		std::array<std::byte, k_block_bytes> other{};
		exact.m_mode_mask = k_mode_1;
		exact.m_force_alpha = false;
		bc7enc_compress_block(other.data(), pixels.data(), &exact);
		if (error_of(other.data(), pixels, alpha) < error_of(out, pixels, alpha)) std::memcpy(out, other.data(), other.size());
	}

	// x and y of each vector at a length of 1, which z is made of again in the shader.
	void normalize_vectors(std::vector<std::uint8_t>& rgba)
	{
		for (std::size_t at = 0; at + 3 < rgba.size(); at += 4) {
			std::array<double, 3> v{};
			for (std::size_t c = 0; c < 3; ++c) v[c] = rgba[at + c] / 127.5 - 1.0;
			v[2] = std::max(v[2], 0.0);
			const double length = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
			if (length < 1e-3) v = { 0.0, 0.0, 1.0 };
			else for (double& part : v) part /= length;
			for (std::size_t c = 0; c < 2; ++c) rgba[at + c] = static_cast<std::uint8_t>(std::lround((v[c] + 1.0) * 127.5));
		}
	}

	block_pixels pixels_of_block(const std::vector<std::uint8_t>& rgba, std::uint32_t width, std::uint32_t height, std::uint32_t block_x,
		std::uint32_t block_y)
	{
		block_pixels out;
		for (std::uint32_t y = 0; y < 4; ++y) {
			for (std::uint32_t x = 0; x < 4; ++x) {
				// The texels of an edge block outside the picture repeat its last ones.
				const std::size_t from_x = std::min(block_x * 4 + x, width - 1);
				const std::size_t from_y = std::min(block_y * 4 + y, height - 1);
				std::memcpy(out.data() + (std::size_t{ y } * 4 + x) * 4, rgba.data() + (from_y * width + from_x) * 4, 4);
			}
		}
		return out;
	}

	std::vector<std::byte> encode_level(const std::vector<std::uint8_t>& rgba, std::uint32_t width, std::uint32_t height, img::block_format format,
		const std::stop_token& stop)
	{
		const std::uint32_t across = (width + 3) / 4;
		const std::uint32_t down = (height + 3) / 4;
		std::vector<std::byte> out(static_cast<std::size_t>(img::block_level_bytes(width, height)));
		std::atomic<std::uint32_t> next_row = 0;
		const auto work = [&] {
			for (std::uint32_t row = next_row++; row < down && !stop.stop_requested(); row = next_row++) {
				for (std::uint32_t column = 0; column < across; ++column) {
					const block_pixels pixels = pixels_of_block(rgba, width, height, column, row);
					std::byte* block = out.data() + (std::size_t{ row } * across + column) * k_block_bytes;
					if (format == img::block_format::bc5) rgbcx::encode_bc5_hq(block, pixels.data(), 0, 1, 4);
					else encode_bc7(pixels, block);
				}
			}
		};
		{
			std::vector<std::jthread> helpers;
			const std::uint32_t threads = std::min(std::max(std::thread::hardware_concurrency(), 1u), std::max(down / 8, 1u));
			for (std::uint32_t i = 1; i < threads; ++i) helpers.emplace_back(work);
			work();
		}
		return out;
	}

	// RGBA8 with the bottom row first.
	std::vector<std::uint8_t> to_rgba(const img::image& picture)
	{
		const auto width = static_cast<std::size_t>(picture.width());
		const auto height = static_cast<std::size_t>(picture.height());
		const auto channels = static_cast<std::size_t>(picture.channels());
		std::vector<std::uint8_t> out(width * height * 4);
		for (std::size_t y = 0; y < height; ++y) {
			const std::size_t from = picture.flipped() == img::image_flip::vertical ? y : height - 1 - y;
			const unsigned char* in = picture.data() + from * width * channels;
			std::uint8_t* to = out.data() + y * width * 4;
			for (std::size_t x = 0; x < width; ++x, in += channels, to += 4) {
				const bool grey = channels == 2;
				to[0] = in[0];
				to[1] = in[grey ? 0 : 1];
				to[2] = in[grey ? 0 : 2];
				to[3] = grey ? in[1] : channels == 4 ? in[3] : std::uint8_t{ 255 };
			}
		}
		return out;
	}

	// How much of each source texel lies under one output texel of a line, in `out_side`-ths of a texel.
	struct overlap
	{
		std::uint32_t first = 0;
		std::vector<std::uint32_t> weights;
	};

	std::vector<overlap> overlaps(std::uint32_t side, std::uint32_t out_side)
	{
		std::vector<overlap> out(out_side);
		for (std::uint32_t to = 0; to < out_side; ++to) {
			const std::uint64_t begin = std::uint64_t{ to } * side;
			const std::uint64_t end = begin + side;
			out[to].first = static_cast<std::uint32_t>(begin / out_side);
			for (std::uint64_t from = out[to].first; from * out_side < end; ++from) {
				const std::uint64_t low = std::max(begin, from * out_side);
				const std::uint64_t high = std::min(end, (from + 1) * out_side);
				out[to].weights.push_back(static_cast<std::uint32_t>(high - low));
			}
		}
		return out;
	}

	std::vector<std::uint8_t> next_level(const std::vector<std::uint8_t>& rgba, std::uint32_t width, std::uint32_t height)
	{
		const std::uint32_t out_width = img::mip_side(width, 1);
		const std::uint32_t out_height = img::mip_side(height, 1);
		const std::vector<overlap> columns = overlaps(width, out_width);
		const std::vector<overlap> rows = overlaps(height, out_height);
		const std::uint64_t whole = std::uint64_t{ width } * height;
		std::vector<std::uint8_t> out(std::size_t{ out_width } * out_height * 4);
		for (std::uint32_t y = 0; y < out_height; ++y) {
			for (std::uint32_t x = 0; x < out_width; ++x) {
				std::array<std::uint64_t, 4> sum{};
				for (std::size_t j = 0; j < rows[y].weights.size(); ++j) {
					const std::uint8_t* in = rgba.data() + ((rows[y].first + j) * width + columns[x].first) * 4;
					for (const std::uint32_t weight : columns[x].weights) {
						for (std::size_t c = 0; c < 4; ++c) sum[c] += std::uint64_t{ weight } * rows[y].weights[j] * *in++;
					}
				}
				std::uint8_t* to = out.data() + (std::size_t{ y } * out_width + x) * 4;
				for (std::size_t c = 0; c < 4; ++c) to[c] = static_cast<std::uint8_t>((sum[c] + whole / 2) / whole);
			}
		}
		return out;
	}
}

std::vector<std::vector<std::uint8_t>> gck::mip_chain(std::vector<std::uint8_t> rgba, std::uint32_t width, std::uint32_t height)
{
	std::vector<std::vector<std::uint8_t>> levels;
	const std::uint32_t count = img::full_mip_chain(width, height);
	levels.reserve(count);
	levels.push_back(std::move(rgba));
	for (std::uint32_t level = 1; level < count; ++level) {
		levels.push_back(next_level(levels.back(), img::mip_side(width, level - 1), img::mip_side(height, level - 1)));
	}
	return levels;
}

gck::encoded_texture gck::encode_texture(std::span<const std::byte> picture, img::block_format wanted, std::stop_token stop)
{
	const auto keep = [](std::string why) { return encoded_texture{ {}, std::move(why) }; };
	int width = 0;
	int height = 0;
	int channels = 0;
	const auto* bytes = reinterpret_cast<const unsigned char*>(picture.data());
	if (picture.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())
		|| !img::image::info_from_memory(bytes, static_cast<int>(picture.size()), width, height, channels)) {
		return keep("not a picture the engine reads");
	}
	// The limits of the game's own decoder (res::pct_adapter): what it refuses is not made to load here.
	constexpr int most = res::image_format::max_picture_side;
	if (width < 1 || height < 1 || width > most || height > most || channels < 1 || channels > 4
		|| static_cast<std::size_t>(width) * static_cast<std::size_t>(height) > res::image_format::max_picture_decoded_bytes / static_cast<std::size_t>(channels)) {
		return keep("too large to decode");
	}
	if (channels == 1) return keep("one channel takes no more room as it is");
	if (static_cast<std::uint32_t>(std::min(width, height)) < k_least_side) return keep("too small to gain anything");
	const img::image decoded = img::image::read_from_memory(bytes, static_cast<int>(picture.size()));
	if (!decoded.data()) return keep("not a picture the engine reads");

	init_encoders();
	encoded_texture out;
	out.image.format = wanted;
	out.image.width = static_cast<std::uint32_t>(width);
	out.image.height = static_cast<std::uint32_t>(height);
	std::vector<std::uint8_t> rgba = to_rgba(decoded);
	if (wanted == img::block_format::bc5) {
		// Data beside the vector (a height in the alpha) would be lost too.
		for (std::size_t at = 0; at < rgba.size(); at += 4) {
			if (rgba[at + 2] < k_least_normal_blue || rgba[at + 3] != 255) out.image.format = img::block_format::bc7;
		}
	}
	std::vector<std::vector<std::uint8_t>> levels = mip_chain(std::move(rgba), out.image.width, out.image.height);
	for (std::uint32_t level = 0; level < levels.size(); ++level) {
		if (out.image.format == img::block_format::bc5) normalize_vectors(levels[level]);
		out.image.levels.push_back(encode_level(levels[level], img::mip_side(out.image.width, level), img::mip_side(out.image.height, level),
			out.image.format, stop));
	}
	if (stop.stop_requested()) return keep("stopped");
	return out;
}
