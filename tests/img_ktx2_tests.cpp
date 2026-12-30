#include <boost/test/unit_test.hpp>
#include <snk/image/img_ktx2.h>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// The files the cook keeps compressed textures in (#2103). A game reads them from its pack, which may be damaged or foreign.
namespace {

img::block_image sample(img::block_format format, std::uint32_t width, std::uint32_t height)
{
	img::block_image image;
	image.format = format;
	image.width = width;
	image.height = height;
	std::uint8_t next = 1;
	for (std::uint32_t level = 0; level < img::full_mip_chain(width, height); ++level) {
		image.levels.emplace_back(static_cast<std::size_t>(img::block_level_bytes(img::mip_side(width, level), img::mip_side(height, level))),
			std::byte{ next++ });
	}
	return image;
}

struct ktx2_fixture
{
	std::vector<std::byte> file = img::write_ktx2(sample(img::block_format::bc7, 10, 6));

	void set_u32(std::size_t at, std::uint32_t value)
	{
		for (std::size_t i = 0; i < 4; ++i) file[at + i] = static_cast<std::byte>((value >> (8 * i)) & 0xFF);
	}
	void check_refused(std::string_view reason) const
	{
		img::block_image out;
		const std::string error = img::read_ktx2(file, out);
		BOOST_TEST(error.find(reason) != std::string::npos, "expected '" << reason << "', got '" << error << "'");
		BOOST_TEST(out.levels.empty());
	}
};

}

BOOST_FIXTURE_TEST_SUITE(ImgKtx2Tests, ktx2_fixture)

BOOST_AUTO_TEST_CASE(WhatIsWritten_IsReadBack)
{
	for (const img::block_format format : { img::block_format::bc7, img::block_format::bc5 }) {
		const img::block_image image = sample(format, 10, 6);
		const std::vector<std::byte> written = img::write_ktx2(image);
		BOOST_TEST(img::is_ktx2(written));
		img::block_image read;
		BOOST_REQUIRE_EQUAL(img::read_ktx2(written, read), "");
		BOOST_TEST((read.format == format));
		BOOST_TEST(read.width == 10u);
		BOOST_TEST(read.height == 6u);
		BOOST_TEST((read.levels == image.levels));
		BOOST_TEST((img::write_ktx2(read) == written));
	}
}

BOOST_AUTO_TEST_CASE(ALevel_IsWholeBlocks)
{
	BOOST_TEST(img::block_level_bytes(1, 1) == 16u);
	BOOST_TEST(img::block_level_bytes(4, 4) == 16u);
	BOOST_TEST(img::block_level_bytes(5, 4) == 32u);
	BOOST_TEST(img::full_mip_chain(10, 6) == 4u);
	BOOST_TEST(img::mip_side(10, 3) == 1u);
	BOOST_TEST(img::mip_side(6, 3) == 1u);
}

BOOST_AUTO_TEST_CASE(AFileThatIsNotOurs_IsRefusedWithAReason)
{
	const std::vector<std::byte> good = file;
	const auto with_u32 = [&](std::size_t at, std::uint32_t value, std::string_view reason) {
		file = good;
		set_u32(at, value);
		BOOST_TEST_CONTEXT("at " << at) { check_refused(reason); }
	};
	with_u32(0, 0, "not a KTX2 file");
	with_u32(12, 146, "neither BC7 nor BC5");
	with_u32(20, 0, "is not within");
	with_u32(24, 0xFFFFFFFF, "is not within");
	with_u32(28, 2, "not one 2D picture");
	with_u32(32, 2, "not one 2D picture");
	with_u32(36, 6, "not one 2D picture");
	with_u32(40, 0, "has no 0 levels");
	with_u32(40, 5, "has no 5 levels");
	with_u32(44, 2, "supercompressed");
	with_u32(56, 0xFFFFFFF0, "cut short");
	with_u32(60, 0xFFFFFFF0, "cut short");
	with_u32(60, 0, "from the bottom up");
	with_u32(80, 0xFFFFFFF0, "cut short");
	with_u32(80, 0, "cut short");
	with_u32(84, 0xFFFFFFFF, "cut short");
	with_u32(88, 1, "not what its size needs");
	with_u32(20, 100, "not what its size needs");
}

BOOST_AUTO_TEST_CASE(AFileCutAnywhere_IsRefused)
{
	const std::vector<std::byte> good = file;
	for (std::size_t size = 0; size < good.size(); ++size) {
		file.assign(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(size));
		img::block_image out;
		BOOST_TEST(!img::read_ktx2(file, out).empty(), "a file of " << size << " bytes was read");
	}
}

BOOST_AUTO_TEST_SUITE_END()
