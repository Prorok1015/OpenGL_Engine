#include <boost/test/unit_test.hpp>
#include <snk/image/img_downscale.h>
#include <cstddef>
#include <vector>

// img::downscale_box (#1611): the box filter the asset browser's thumbnails and the texture variants share.

namespace {

using img::row_order;

std::vector<unsigned char> filled(int width, int height, int channels, unsigned char value)
{
	return std::vector<unsigned char>(static_cast<std::size_t>(width) * static_cast<std::size_t>(height) * static_cast<std::size_t>(channels), value);
}

}

BOOST_AUTO_TEST_SUITE(ImgDownscale)

BOOST_AUTO_TEST_CASE(TheChannelCountIsKept_ForOneToFourChannels)
{
	for (int channels = 1; channels <= 4; ++channels) {
		const std::vector<unsigned char> source = filled(4, 4, channels, 90);
		const auto out = img::downscale_box(source.data(), 4, 4, channels, row_order::top_first, 2);
		BOOST_REQUIRE(out.has_value());
		BOOST_TEST(out->channels == channels);
		BOOST_TEST(out->width == 2);
		BOOST_TEST(out->height == 2);
		BOOST_REQUIRE(out->bytes.size() == static_cast<std::size_t>(2 * 2 * channels));
		for (const unsigned char byte : out->bytes) BOOST_TEST(byte == 90);
	}
}

BOOST_AUTO_TEST_CASE(APictureThatFits_IsCopiedNotEnlarged)
{
	const std::vector<unsigned char> source = { 1, 2, 3, 4, 5, 6 };
	const auto out = img::downscale_box(source.data(), 3, 2, 1, row_order::top_first, 128);
	BOOST_REQUIRE(out.has_value());
	BOOST_TEST(out->width == 3);
	BOOST_TEST(out->height == 2);
	BOOST_TEST(out->bytes == source, boost::test_tools::per_element());
}

BOOST_AUTO_TEST_CASE(TheLongestSideIsAtMostTheLimit_AndTheAspectIsKept)
{
	const std::vector<unsigned char> wide = filled(200, 100, 3, 10);
	const auto out = img::downscale_box(wide.data(), 200, 100, 3, row_order::top_first, 50);
	BOOST_REQUIRE(out.has_value());
	BOOST_TEST(out->width == 50);
	BOOST_TEST(out->height == 25);

	const std::vector<unsigned char> thin = filled(10, 1000, 4, 10);
	const auto tall = img::downscale_box(thin.data(), 10, 1000, 4, row_order::top_first, 64);
	BOOST_REQUIRE(tall.has_value());
	BOOST_TEST(tall->height == 64);
	BOOST_TEST(tall->width == 1);
}

BOOST_AUTO_TEST_CASE(ARatioThatIsNotWhole_AveragesBlocksOfTwoSizes_EverySourcePixelOnce)
{
	// Three pixels to two: the first output pixel is the first source pixel, the second is the mean of the other two.
	const std::vector<unsigned char> source = { 200, 100, 0 };
	const auto out = img::downscale_box(source.data(), 3, 1, 1, row_order::top_first, 2);
	BOOST_REQUIRE(out.has_value());
	BOOST_REQUIRE(out->width == 2);
	BOOST_TEST(out->bytes[0] == 200);
	BOOST_TEST(out->bytes[1] == 50);
}

BOOST_AUTO_TEST_CASE(TheRowOrderOfTheInputAndOfTheOutputAreIndependent)
{
	// 1 x 2: the top row is 10, the bottom row is 200.
	const std::vector<unsigned char> top_first = { 10, 200 };
	const std::vector<unsigned char> bottom_first = { 200, 10 };

	const auto same = img::downscale_box(top_first.data(), 1, 2, 1, row_order::top_first, 8, row_order::top_first);
	BOOST_REQUIRE(same.has_value());
	BOOST_TEST(same->bytes[0] == 10);
	BOOST_TEST(same->bytes[1] == 200);

	const auto flipped_in = img::downscale_box(bottom_first.data(), 1, 2, 1, row_order::bottom_first, 8, row_order::top_first);
	BOOST_REQUIRE(flipped_in.has_value());
	BOOST_TEST(flipped_in->bytes[0] == 10);
	BOOST_TEST(flipped_in->bytes[1] == 200);

	const auto flipped_out = img::downscale_box(top_first.data(), 1, 2, 1, row_order::top_first, 8, row_order::bottom_first);
	BOOST_REQUIRE(flipped_out.has_value());
	BOOST_TEST(flipped_out->bytes[0] == 200);
	BOOST_TEST(flipped_out->bytes[1] == 10);

	// A picture a texture takes (bottom row first) shrunk to the same order keeps its rows where they were.
	const auto texture = img::downscale_box(bottom_first.data(), 1, 2, 1, row_order::bottom_first, 1, row_order::bottom_first);
	BOOST_REQUIRE(texture.has_value());
	BOOST_TEST(texture->height == 1);
	BOOST_TEST(texture->bytes[0] == 105);
}

BOOST_AUTO_TEST_CASE(ABadPicture_OrALimit_GivesNothing)
{
	const std::vector<unsigned char> source = filled(2, 2, 4, 1);
	BOOST_TEST(!img::downscale_box(nullptr, 2, 2, 4, row_order::top_first, 8).has_value());
	BOOST_TEST(!img::downscale_box(source.data(), 0, 2, 4, row_order::top_first, 8).has_value());
	BOOST_TEST(!img::downscale_box(source.data(), 2, 0, 4, row_order::top_first, 8).has_value());
	BOOST_TEST(!img::downscale_box(source.data(), 2, 2, 0, row_order::top_first, 8).has_value());
	BOOST_TEST(!img::downscale_box(source.data(), 2, 2, 5, row_order::top_first, 8).has_value());
	BOOST_TEST(!img::downscale_box(source.data(), 2, 2, 4, row_order::top_first, 0).has_value());
	BOOST_TEST(!img::downscale_box(source.data(), 2, 2, 4, row_order::top_first, -3).has_value());
}

BOOST_AUTO_TEST_CASE(AVeryLongPicture_KeepsAtLeastOnePixelOnItsShortSide)
{
	const std::vector<unsigned char> strip = filled(4096, 2, 1, 7);
	const auto out = img::downscale_box(strip.data(), 4096, 2, 1, row_order::top_first, 16);
	BOOST_REQUIRE(out.has_value());
	BOOST_TEST(out->width == 16);
	BOOST_TEST(out->height == 1);
}

BOOST_AUTO_TEST_SUITE_END()
