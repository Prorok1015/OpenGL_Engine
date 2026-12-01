#include <boost/test/unit_test.hpp>
#include <snk/image/img_downscale.h>
#include <cstddef>
#include <optional>
#include <vector>

// img::downscale_box (#1611): the area-weighted box filter the asset browser's thumbnails and the texture variants share.

namespace {

using img::row_order;

std::vector<unsigned char> filled(int width, int height, int channels, unsigned char value)
{
	return std::vector<unsigned char>(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * static_cast<std::size_t>(channels), value);
}

struct result
{
	bool ok = false;
	int width = 0;
	int height = 0;
	std::vector<unsigned char> bytes;
};

result shrink(const std::vector<unsigned char>& source, int width, int height, int channels, int max_side,
	row_order input = row_order::top_first, row_order output = row_order::top_first)
{
	result out;
	out.ok = img::downscale_box(source, width, height, channels, input, max_side, output, out.bytes, out.width, out.height);
	return out;
}

}

BOOST_AUTO_TEST_SUITE(ImgDownscale)

BOOST_AUTO_TEST_CASE(TheChannelCountIsKept_ForOneToFourChannels)
{
	for (int channels = 1; channels <= 4; ++channels) {
		const result out = shrink(filled(4, 4, channels, 90), 4, 4, channels, 2);
		BOOST_REQUIRE(out.ok);
		BOOST_TEST(out.width == 2);
		BOOST_TEST(out.height == 2);
		BOOST_REQUIRE(out.bytes.size() == static_cast<std::size_t>(2 * 2 * channels));
		for (const unsigned char byte : out.bytes) BOOST_TEST(byte == 90);
	}
}

BOOST_AUTO_TEST_CASE(APictureThatFits_IsCopiedNotEnlarged_ForEveryChannelCount)
{
	for (int channels = 1; channels <= 4; ++channels) {
		std::vector<unsigned char> source(static_cast<std::size_t>(3 * 2 * channels));
		for (std::size_t i = 0; i < source.size(); ++i) source[i] = static_cast<unsigned char>(i * 7 + 1);
		const result out = shrink(source, 3, 2, channels, 4096);
		BOOST_REQUIRE(out.ok);
		BOOST_TEST(out.width == 3);
		BOOST_TEST(out.height == 2);
		BOOST_TEST(out.bytes == source, boost::test_tools::per_element());
	}
}

BOOST_AUTO_TEST_CASE(TheLongestSideIsAtMostTheLimit_AndTheAspectIsKept)
{
	const result wide = shrink(filled(200, 100, 3, 10), 200, 100, 3, 50);
	BOOST_REQUIRE(wide.ok);
	BOOST_TEST(wide.width == 50);
	BOOST_TEST(wide.height == 25);

	const result tall = shrink(filled(10, 1000, 4, 10), 10, 1000, 4, 64);
	BOOST_REQUIRE(tall.ok);
	BOOST_TEST(tall.height == 64);
	BOOST_TEST(tall.width == 1);
}

BOOST_AUTO_TEST_CASE(ARatioThatIsNotWhole_WeighsEachPixelByTheAreaUnderTheOutputPixel)
{
	// Three pixels to two: the first output pixel is 2/3 of the first source pixel and 1/3 of the second (200, 100 -> 167), the
	// second is 1/3 of the second and 2/3 of the third (100, 0 -> 33).
	const result out = shrink({ 200, 100, 0 }, 3, 1, 1, 2);
	BOOST_REQUIRE(out.ok);
	BOOST_REQUIRE(out.width == 2);
	BOOST_TEST(out.bytes[0] == 167);
	BOOST_TEST(out.bytes[1] == 33);
}

BOOST_AUTO_TEST_CASE(ATwoDimensionalRatioThatIsNotWhole_WeighsBothAxes)
{
	// 3 x 3 to 2 x 2, only the middle pixel is lit: it is 1/3 x 1/3 of each corner output pixel, so 255 / 9.
	std::vector<unsigned char> source(9, 0);
	source[4] = 255;
	const result out = shrink(source, 3, 3, 1, 2);
	BOOST_REQUIRE(out.ok);
	BOOST_REQUIRE(out.bytes.size() == 4u);
	for (const unsigned char byte : out.bytes) BOOST_TEST(byte == 28);
}

BOOST_AUTO_TEST_CASE(EveryChannelOfAPixelIsWeighedByItself_AlsoWhenTheRatioIsNotWhole)
{
	// Three pixels of three channels to two.
	const result out = shrink({ 200, 0, 10, 100, 0, 10, 0, 255, 10 }, 3, 1, 3, 2);
	BOOST_REQUIRE(out.ok);
	const std::vector<unsigned char> expected = { 167, 0, 10, 33, 170, 10 };
	BOOST_TEST(out.bytes == expected, boost::test_tools::per_element());
}

BOOST_AUTO_TEST_CASE(AHalfRoundsUp)
{
	const result out = shrink({ 1, 2 }, 2, 1, 1, 1);
	BOOST_REQUIRE(out.ok);
	BOOST_TEST(out.width == 1);
	BOOST_TEST(out.bytes[0] == 2);
}

BOOST_AUTO_TEST_CASE(AWholeRatio_IsThePlainMeanOfItsBlock)
{
	const result out = shrink({ 10, 20, 30, 40, 50, 60, 70, 80 }, 4, 2, 1, 2);
	BOOST_REQUIRE(out.ok);
	BOOST_REQUIRE(out.width == 2);
	BOOST_REQUIRE(out.height == 1);
	BOOST_TEST(out.bytes[0] == 35);
	BOOST_TEST(out.bytes[1] == 55);
}

BOOST_AUTO_TEST_CASE(TheRowOrderOfTheInputAndOfTheOutputAreIndependent)
{
	// 1 x 2: the top row is 10, the bottom row is 200.
	const std::vector<unsigned char> top_first = { 10, 200 };
	const std::vector<unsigned char> bottom_first = { 200, 10 };

	const result same = shrink(top_first, 1, 2, 1, 8, row_order::top_first, row_order::top_first);
	BOOST_REQUIRE(same.ok);
	BOOST_TEST(same.bytes[0] == 10);
	BOOST_TEST(same.bytes[1] == 200);

	const result flipped_in = shrink(bottom_first, 1, 2, 1, 8, row_order::bottom_first, row_order::top_first);
	BOOST_REQUIRE(flipped_in.ok);
	BOOST_TEST(flipped_in.bytes[0] == 10);
	BOOST_TEST(flipped_in.bytes[1] == 200);

	const result flipped_out = shrink(top_first, 1, 2, 1, 8, row_order::top_first, row_order::bottom_first);
	BOOST_REQUIRE(flipped_out.ok);
	BOOST_TEST(flipped_out.bytes[0] == 200);
	BOOST_TEST(flipped_out.bytes[1] == 10);

	// A picture a texture takes (bottom row first) shrunk to the same order keeps its rows where they were.
	const result texture = shrink(bottom_first, 1, 2, 1, 1, row_order::bottom_first, row_order::bottom_first);
	BOOST_REQUIRE(texture.ok);
	BOOST_TEST(texture.height == 1);
	BOOST_TEST(texture.bytes[0] == 105);
}

BOOST_AUTO_TEST_CASE(ABadPicture_AShortBuffer_OrALimit_ReturnsFalseAndLeavesTheOutputAlone)
{
	const std::vector<unsigned char> source = filled(2, 2, 4, 1);
	std::vector<unsigned char> dst = { 9, 9 };
	int w = 7;
	int h = 8;
	const auto call = [&](std::span<const unsigned char> data, int width, int height, int channels, int max_side) {
		return img::downscale_box(data, width, height, channels, row_order::top_first, max_side, row_order::top_first, dst, w, h);
	};
	BOOST_TEST(!call({}, 2, 2, 4, 8));
	BOOST_TEST(!call(source, 0, 2, 4, 8));
	BOOST_TEST(!call(source, 2, 0, 4, 8));
	BOOST_TEST(!call(source, 2, 2, 0, 8));
	BOOST_TEST(!call(source, 2, 2, 5, 8));
	BOOST_TEST(!call(source, 2, 2, 4, 0));
	BOOST_TEST(!call(source, 2, 2, 4, -3));
	BOOST_TEST(!call(std::span<const unsigned char>(source.data(), 15), 2, 2, 4, 8));
	BOOST_TEST(call(source, 2, 2, 4, 8));
	BOOST_TEST(w == 2);
	BOOST_TEST(h == 2);

	std::vector<unsigned char> kept = { 9, 9 };
	int kept_w = 7;
	int kept_h = 8;
	BOOST_TEST(!img::downscale_box(source, 2, 2, 5, row_order::top_first, 8, row_order::top_first, kept, kept_w, kept_h));
	BOOST_TEST(kept.size() == 2u);
	BOOST_TEST(kept_w == 7);
	BOOST_TEST(kept_h == 8);
}

BOOST_AUTO_TEST_CASE(ALongStrip_KeepsAtLeastOnePixelOnItsShortSide_InBothDirections)
{
	const result across = shrink(filled(4096, 2, 1, 7), 4096, 2, 1, 16);
	BOOST_REQUIRE(across.ok);
	BOOST_TEST(across.width == 16);
	BOOST_TEST(across.height == 1);

	const result down = shrink(filled(1, 1000, 1, 40), 1, 1000, 1, 10);
	BOOST_REQUIRE(down.ok);
	BOOST_TEST(down.width == 1);
	BOOST_TEST(down.height == 10);
	for (const unsigned char byte : down.bytes) BOOST_TEST(byte == 40);

	const result thin = shrink(filled(1000, 1, 2, 40), 1000, 1, 2, 10);
	BOOST_REQUIRE(thin.ok);
	BOOST_TEST(thin.width == 10);
	BOOST_TEST(thin.height == 1);
}

BOOST_AUTO_TEST_CASE(ALargeNonWholeRatio_KeepsAFlatPictureFlat)
{
	// The weights of an output pixel add up to the whole of it: a flat picture stays flat at any ratio.
	const result out = shrink(filled(8192, 3, 1, 201), 8192, 3, 1, 3000);
	BOOST_REQUIRE(out.ok);
	BOOST_TEST(out.width == 3000);
	for (const unsigned char byte : out.bytes) BOOST_REQUIRE(byte == 201);
}

BOOST_AUTO_TEST_SUITE_END()
