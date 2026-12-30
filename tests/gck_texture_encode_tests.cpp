#include <boost/test/unit_test.hpp>
#include "gck_texture_encode.h"
#include <snk/image/img_image.h>
#include <bc7decomp.h>
#include <rgbcx.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <stop_token>
#include <vector>

// What compressing a texture for the GPU may lose (#2103).
namespace {

using pixel = std::array<std::uint8_t, 4>;
using painter = std::function<pixel(int x, int y)>;

std::vector<std::byte> png(int width, int height, int channels, const painter& paint)
{
	std::vector<unsigned char> bytes;
	for (int y = 0; y < height; ++y) {
		for (int x = 0; x < width; ++x) {
			const pixel colour = paint(x, y);
			bytes.insert(bytes.end(), colour.begin(), colour.begin() + channels);
		}
	}
	std::vector<std::byte> file;
	img::image::write_to_memory(img::image_type::png, bytes.data(), width, height, channels, file);
	return file;
}

// The texels of a level, RGBA8, as a GPU reads them.
std::vector<std::uint8_t> decoded(const img::block_image& image, std::uint32_t level)
{
	const std::uint32_t width = img::mip_side(image.width, level);
	const std::uint32_t height = img::mip_side(image.height, level);
	const std::uint32_t across = (width + 3) / 4;
	std::vector<std::uint8_t> out(std::size_t{ width } * height * 4);
	for (std::uint32_t y = 0; y < height; ++y) {
		for (std::uint32_t x = 0; x < width; ++x) {
			const std::byte* block = image.levels[level].data() + (std::size_t{ y / 4 } * across + x / 4) * 16;
			std::array<std::uint8_t, 64> texels{};
			if (image.format == img::block_format::bc7) {
				std::array<bc7decomp::color_rgba, 16> colours;
				BOOST_REQUIRE(bc7decomp::unpack_bc7(block, colours.data()));
				for (std::size_t i = 0; i < 16; ++i) std::copy_n(colours[i].m_comps, 4, texels.begin() + static_cast<std::ptrdiff_t>(i * 4));
			} else {
				rgbcx::unpack_bc5(block, texels.data(), 0, 1, 4);
			}
			const std::size_t from = (std::size_t{ y % 4 } * 4 + x % 4) * 4;
			std::copy_n(texels.begin() + static_cast<std::ptrdiff_t>(from), 4, out.begin() + static_cast<std::ptrdiff_t>((std::size_t{ y } * width + x) * 4));
		}
	}
	return out;
}

// The picture as the engine keeps it: RGBA8, the bottom row first.
std::vector<std::uint8_t> bottom_up(int width, int height, const painter& paint)
{
	std::vector<std::uint8_t> out;
	for (int y = height; y-- > 0;) {
		for (int x = 0; x < width; ++x) {
			const pixel colour = paint(x, y);
			out.insert(out.end(), colour.begin(), colour.end());
		}
	}
	return out;
}

struct difference
{
	int most = 0;
	double mean = 0.0;
};

difference between(const std::vector<std::uint8_t>& a, const std::vector<std::uint8_t>& b, std::size_t channel)
{
	BOOST_REQUIRE_EQUAL(a.size(), b.size());
	difference out;
	for (std::size_t at = channel; at < a.size(); at += 4) {
		const int off = std::abs(static_cast<int>(a[at]) - static_cast<int>(b[at]));
		out.most = std::max(out.most, off);
		out.mean += off;
	}
	out.mean /= static_cast<double>(a.size()) / 4.0;
	return out;
}

std::uint8_t byte_of(double value)
{
	return static_cast<std::uint8_t>(std::lround(std::clamp(value, 0.0, 255.0)));
}

pixel waves(int x, int y)
{
	return { byte_of(128 + 100 * std::sin(x * 0.11)), byte_of(128 + 100 * std::cos(y * 0.07)), byte_of(128 + 90 * std::sin((x + y) * 0.05)), 255 };
}

// Gentle bumps, a normal of length 1.
pixel bumps(int x, int y)
{
	const double nx = 0.5 * std::sin(x * 0.15);
	const double ny = 0.5 * std::cos(y * 0.11);
	const double nz = std::sqrt(1.0 - nx * nx - ny * ny);
	return { byte_of((nx + 1) * 127.5), byte_of((ny + 1) * 127.5), byte_of((nz + 1) * 127.5), 255 };
}

img::block_image encoded(const std::vector<std::byte>& file, img::block_format wanted)
{
	gck::encoded_texture made = gck::encode_texture(file, wanted, std::stop_token{});
	BOOST_REQUIRE_EQUAL(made.kept, "");
	return std::move(made.image);
}

}

BOOST_AUTO_TEST_SUITE(GameCookTextureEncode)

BOOST_AUTO_TEST_CASE(EveryLevelOfAPicture_IsCloseToTheMeansOfThePicture)
{
	// Sides that are no multiple of 4 and halve to odd ones.
	constexpr int width = 90;
	constexpr int height = 54;
	const img::block_image image = encoded(png(width, height, 3, waves), img::block_format::bc7);
	BOOST_TEST((image.format == img::block_format::bc7));
	const auto expected = gck::mip_chain(bottom_up(width, height, waves), width, height);
	BOOST_REQUIRE_EQUAL(image.levels.size(), 7u);
	BOOST_REQUIRE_EQUAL(expected.size(), image.levels.size());
	for (std::uint32_t level = 0; level < 3; ++level) {
		const std::vector<std::uint8_t> read = decoded(image, level);
		for (std::size_t channel = 0; channel < 3; ++channel) {
			const difference off = between(read, expected[level], channel);
			BOOST_TEST(off.mean < 7.0, "level " << level << ", channel " << channel << ": " << off.mean);
			BOOST_TEST(off.most < 35, "level " << level << ", channel " << channel << ": " << off.most);
		}
	}
	// Opaque to the last level: a texel of 254 lets what is behind it through.
	for (std::uint32_t level = 0; level < image.levels.size(); ++level) {
		BOOST_TEST(between(decoded(image, level), expected[level], 3).most == 0);
	}
}

BOOST_AUTO_TEST_CASE(ALevel_IsTheMeanOfTheTexelsUnderIt)
{
	// 3 x 2 over 1 x 1, and 4 x 2 over 2 x 1.
	const std::vector<std::uint8_t> three{ 0, 0, 0, 0, 30, 0, 0, 0, 60, 0, 0, 0, 90, 0, 0, 0, 120, 0, 0, 0, 150, 0, 0, 255 };
	const auto odd = gck::mip_chain(three, 3, 2);
	BOOST_REQUIRE_EQUAL(odd.size(), 2u);
	BOOST_TEST((odd[1] == std::vector<std::uint8_t>{ 75, 0, 0, 43 }));
	std::vector<std::uint8_t> four;
	for (const int red : { 0, 2, 100, 104, 4, 6, 108, 112 }) four.insert(four.end(), { static_cast<std::uint8_t>(red), 9, 8, 7 });
	BOOST_TEST((gck::mip_chain(four, 4, 2)[1] == std::vector<std::uint8_t>{ 3, 9, 8, 7, 106, 9, 8, 7 }));
}

BOOST_AUTO_TEST_CASE(OneAlpha_StaysExact_AndAChangingOneClose)
{
	constexpr int side = 64;
	// Opaque on the left, clear with a colour on the right: 254 or 1 would show.
	const painter cut = [](int x, int y) {
		pixel colour = waves(x, y);
		colour[3] = x < side / 2 ? 255 : 0;
		return colour;
	};
	const std::vector<std::uint8_t> sharp = decoded(encoded(png(side, side, 4, cut), img::block_format::bc7), 0);
	BOOST_TEST(between(sharp, bottom_up(side, side, cut), 3).most == 0);

	const painter fade = [](int x, int y) {
		pixel colour = waves(x, y);
		colour[3] = static_cast<std::uint8_t>(x * 4);
		return colour;
	};
	const difference off = between(decoded(encoded(png(side, side, 4, fade), img::block_format::bc7), 0), bottom_up(side, side, fade), 3);
	BOOST_TEST(off.mean < 4.0, off.mean);
	BOOST_TEST(off.most < 24, off.most);
}

BOOST_AUTO_TEST_CASE(ANormalMap_KeepsItsDirectionsInTwoChannels)
{
	constexpr int side = 64;
	const img::block_image image = encoded(png(side, side, 3, bumps), img::block_format::bc5);
	BOOST_TEST((image.format == img::block_format::bc5));
	const auto expected = gck::mip_chain(bottom_up(side, side, bumps), side, side);
	for (std::uint32_t level = 0; level < 3; ++level) {
		const std::vector<std::uint8_t> read = decoded(image, level);
		double worst = 0.0;
		for (std::size_t at = 0; at < read.size(); at += 4) {
			// As snkNormal of snk_common.glsl makes it.
			const double x = read[at] / 127.5 - 1.0;
			const double y = read[at + 1] / 127.5 - 1.0;
			const double z = std::sqrt(std::max(1.0 - x * x - y * y, 0.0));
			std::array<double, 3> was{};
			for (std::size_t c = 0; c < 3; ++c) was[c] = expected[level][at + c] / 127.5 - 1.0;
			const double length = std::sqrt(was[0] * was[0] + was[1] * was[1] + was[2] * was[2]);
			const double cosine = (x * was[0] + y * was[1] + z * was[2]) / length;
			worst = std::max(worst, std::acos(std::clamp(cosine, -1.0, 1.0)) * 57.29578);
		}
		BOOST_TEST(worst < 7.0, "level " << level << ": " << worst << " degrees");
	}
}

BOOST_AUTO_TEST_CASE(ANormalMapThatTwoChannelsCannotHold_KeepsAllOfThem)
{
	const painter inwards = [](int x, int y) {
		pixel normal = bumps(x, y);
		if (x == 3 && y == 5) normal[2] = 10;
		return normal;
	};
	BOOST_TEST((encoded(png(32, 32, 3, inwards), img::block_format::bc5).format == img::block_format::bc7));
	const painter with_height = [](int x, int y) {
		pixel normal = bumps(x, y);
		normal[3] = static_cast<std::uint8_t>(x * 8);
		return normal;
	};
	BOOST_TEST((encoded(png(32, 32, 4, with_height), img::block_format::bc5).format == img::block_format::bc7));
}

BOOST_AUTO_TEST_CASE(TheSamePicture_GivesTheSameBytes)
{
	const std::vector<std::byte> file = png(128, 128, 3, waves);
	for (const img::block_format format : { img::block_format::bc7, img::block_format::bc5 }) {
		BOOST_TEST((encoded(file, format).levels == encoded(file, format).levels));
	}
}

BOOST_AUTO_TEST_CASE(APictureThatGainsNothing_StaysAsItIs)
{
	const auto kept = [](const std::vector<std::byte>& file) {
		const gck::encoded_texture made = gck::encode_texture(file, img::block_format::bc7, std::stop_token{});
		BOOST_TEST(made.image.levels.empty());
		return made.kept;
	};
	BOOST_TEST(kept(png(64, 64, 1, waves)) != "");
	BOOST_TEST(kept(png(64, 8, 3, waves)) != "");
	BOOST_TEST(kept(std::vector<std::byte>(100, std::byte{ 7 })) != "");
	BOOST_TEST(kept({}) != "");
	std::stop_source stopped;
	stopped.request_stop();
	BOOST_TEST(gck::encode_texture(png(64, 64, 3, waves), img::block_format::bc7, stopped.get_token()).image.levels.empty());
}

BOOST_AUTO_TEST_SUITE_END()
