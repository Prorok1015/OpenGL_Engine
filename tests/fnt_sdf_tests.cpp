#include <snk/font_rasterizer/fnt_sdf.h>

#include <boost/test/unit_test.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace
{
	std::vector<std::byte> read_font(const char* file)
	{
		const std::filesystem::path path = std::filesystem::path(SNK_CORE_RES_DIR) / "fonts" / file;
		std::ifstream stream(path, std::ios::binary);
		BOOST_REQUIRE_MESSAGE(stream.good(), path.string());
		const std::vector<char> chars((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
		std::vector<std::byte> bytes(chars.size());
		for (std::size_t i = 0; i < chars.size(); ++i) {
			bytes[i] = static_cast<std::byte>(chars[i]);
		}
		return bytes;
	}

	const std::vector<std::byte>& noto_sans()
	{
		static const std::vector<std::byte> bytes = read_font("NotoSans-Regular.ttf");
		return bytes;
	}

	std::uint32_t index_of(char32_t codepoint)
	{
		const std::uint32_t glyph = fnt::glyph_index(noto_sans(), codepoint);
		BOOST_REQUIRE_MESSAGE(glyph != 0, "no glyph for U+" << static_cast<std::uint32_t>(codepoint));
		return glyph;
	}

	fnt::sdf_settings with_spread(std::int32_t spread)
	{
		fnt::sdf_settings settings;
		settings.spread_px = spread;
		return settings;
	}

	bool same(const fnt::sdf_glyph& a, const fnt::sdf_glyph& b)
	{
		return a.glyph == b.glyph && a.ok == b.ok && a.error == b.error && a.width == b.width && a.height == b.height &&
			a.left == b.left && a.top == b.top && a.pixels == b.pixels;
	}

	bool same(const std::vector<fnt::sdf_glyph>& a, const std::vector<fnt::sdf_glyph>& b)
	{
		return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](const auto& x, const auto& y) { return same(x, y); });
	}

	// The 50 glyphs of the parallel test: A..Z and a..x.
	std::vector<std::uint32_t> fifty_letters()
	{
		std::vector<std::uint32_t> glyphs;
		glyphs.reserve(50);
		for (char32_t c = U'A'; c <= U'Z'; ++c) {
			glyphs.push_back(index_of(c));
		}
		for (char32_t c = U'a'; c <= U'x'; ++c) {
			glyphs.push_back(index_of(c));
		}
		return glyphs;
	}

	std::uint32_t read_be32(const std::vector<std::byte>& bytes, std::size_t at)
	{
		std::uint32_t value = 0;
		for (std::size_t i = 0; i < 4; ++i) {
			value = value << 8 | std::to_integer<std::uint32_t>(bytes[at + i]);
		}
		return value;
	}

	// Offset and length of an sfnt table, from the table directory.
	std::pair<std::size_t, std::size_t> table_of(const std::vector<std::byte>& bytes, std::string_view tag)
	{
		const std::size_t tables = std::to_integer<std::size_t>(bytes[4]) << 8 | std::to_integer<std::size_t>(bytes[5]);
		for (std::size_t i = 0; i < tables; ++i) {
			const std::size_t record = 12 + 16 * i;
			if (std::string_view(reinterpret_cast<const char*>(bytes.data() + record), 4) == tag) {
				return { read_be32(bytes, record + 8), read_be32(bytes, record + 12) };
			}
		}
		BOOST_FAIL("no table " << tag);
		return {};
	}

	// Overwrites the table with a fixed pseudo-random pattern, so every run corrupts the same way.
	void scramble(std::vector<std::byte>& bytes, std::string_view tag, std::uint32_t seed)
	{
		const auto [offset, length] = table_of(bytes, tag);
		BOOST_REQUIRE(offset + length <= bytes.size());
		std::uint32_t state = seed;
		for (std::size_t i = 0; i < length; ++i) {
			state = state * 1664525u + 1013904223u;
			bytes[offset + i] = static_cast<std::byte>(state >> 24);
		}
	}

	// What any outcome of untrusted bytes must look like: an entry per glyph, either an error or a bounded bitmap.
	void check_well_formed(const std::vector<fnt::sdf_glyph>& result, const std::vector<std::uint32_t>& glyphs,
		const fnt::sdf_settings& settings)
	{
		BOOST_REQUIRE_EQUAL(result.size(), glyphs.size());
		for (std::size_t i = 0; i < result.size(); ++i) {
			const fnt::sdf_glyph& glyph = result[i];
			BOOST_TEST(glyph.glyph == glyphs[i]);
			if (glyph.ok) {
				BOOST_TEST(glyph.error.empty());
				BOOST_TEST(glyph.width >= 0);
				BOOST_TEST(glyph.height >= 0);
				BOOST_TEST(static_cast<std::uint32_t>(glyph.width) <= settings.max_bitmap_px);
				BOOST_TEST(static_cast<std::uint32_t>(glyph.height) <= settings.max_bitmap_px);
				BOOST_TEST(glyph.pixels.size() == static_cast<std::size_t>(glyph.width) * static_cast<std::size_t>(glyph.height));
			} else {
				BOOST_TEST(!glyph.error.empty());
				BOOST_TEST(glyph.pixels.empty());
			}
		}
	}
}

BOOST_AUTO_TEST_SUITE(FntSdf)

BOOST_AUTO_TEST_CASE(RasterizeSdf_MakesTheGlyphsOfNotoSans)
{
	const std::vector<std::uint32_t> glyphs{ index_of(U'A'), index_of(U'g'), index_of(U'.'), index_of(U' ') };
	const fnt::sdf_settings settings;
	const std::vector<fnt::sdf_glyph> result = fnt::rasterize_sdf(noto_sans(), glyphs, settings);
	BOOST_REQUIRE_EQUAL(result.size(), glyphs.size());
	for (std::size_t i = 0; i < result.size(); ++i) {
		BOOST_TEST(result[i].glyph == glyphs[i]);
		BOOST_TEST_REQUIRE(result[i].ok, result[i].error);
		BOOST_TEST(result[i].pixels.size() == static_cast<std::size_t>(result[i].width) * static_cast<std::size_t>(result[i].height));
	}
	const std::int32_t bound = static_cast<std::int32_t>(settings.em_px) + 2 * settings.spread_px;
	for (std::size_t i = 0; i < 3; ++i) {
		const fnt::sdf_glyph& glyph = result[i];
		BOOST_TEST(glyph.width > 2 * settings.spread_px);
		BOOST_TEST(glyph.height > 2 * settings.spread_px);
		BOOST_TEST(glyph.width <= bound);
		BOOST_TEST(glyph.height <= bound);
		const auto [low, high] = std::minmax_element(glyph.pixels.begin(), glyph.pixels.end());
		// 128 is the outline: the inside reads more, the border of `spread` px around the outline saturates at 0.
		BOOST_TEST(*high > 128);
		BOOST_TEST(*low < 16);
		BOOST_TEST(glyph.pixels.front() < 128);
	}
	// 'A' stands on the baseline, 'g' goes below it.
	BOOST_TEST(result[0].top > 0);
	BOOST_TEST(result[0].top - result[0].height <= 0);
	BOOST_TEST(result[1].top - result[1].height < -settings.spread_px);
	// A space draws nothing.
	BOOST_TEST(result[3].width == 0);
	BOOST_TEST(result[3].height == 0);
	BOOST_TEST(result[3].pixels.empty());
}

BOOST_AUTO_TEST_CASE(RasterizeSdf_ALargerSpreadPadsTheBitmap)
{
	const std::vector<std::uint32_t> glyphs{ index_of(U'A') };
	const std::vector<fnt::sdf_glyph> narrow = fnt::rasterize_sdf(noto_sans(), glyphs, with_spread(4));
	const std::vector<fnt::sdf_glyph> wide = fnt::rasterize_sdf(noto_sans(), glyphs, with_spread(8));
	BOOST_REQUIRE(narrow.size() == 1 && narrow[0].ok);
	BOOST_REQUIRE(wide.size() == 1 && wide[0].ok);
	// FreeType pads the glyph's box with `spread` px on each side.
	BOOST_TEST(wide[0].width == narrow[0].width + 8);
	BOOST_TEST(wide[0].height == narrow[0].height + 8);
	BOOST_TEST(wide[0].left == narrow[0].left - 4);
	BOOST_TEST(wide[0].top == narrow[0].top + 4);
}

BOOST_AUTO_TEST_CASE(RasterizeSdf_TwoSpreadsInParallel_GiveTheSingleThreadedBytes)
{
	// AC 3 of #1653: one font, two spreads, two threads at once, no race (TSan and ASan run this) and the same bytes.
	const std::vector<std::byte>& font = noto_sans();
	const std::vector<std::uint32_t> glyphs = fifty_letters();
	const std::vector<fnt::sdf_glyph> expected4 = fnt::rasterize_sdf(font, glyphs, with_spread(4));
	const std::vector<fnt::sdf_glyph> expected8 = fnt::rasterize_sdf(font, glyphs, with_spread(8));
	BOOST_REQUIRE(std::all_of(expected4.begin(), expected4.end(), [](const auto& glyph) { return glyph.ok; }));
	BOOST_REQUIRE(std::all_of(expected8.begin(), expected8.end(), [](const auto& glyph) { return glyph.ok; }));
	BOOST_REQUIRE(!same(expected4, expected8));

	for (int round = 0; round < 4; ++round) {
		std::vector<fnt::sdf_glyph> got4;
		std::vector<fnt::sdf_glyph> got8;
		// No BOOST_TEST on the threads: Boost.Test is not thread-safe.
		std::thread first([&] { got4 = fnt::rasterize_sdf(font, glyphs, with_spread(4)); });
		std::thread second([&] { got8 = fnt::rasterize_sdf(font, glyphs, with_spread(8)); });
		first.join();
		second.join();
		BOOST_TEST(same(got4, expected4), "round " << round << ", spread 4");
		BOOST_TEST(same(got8, expected8), "round " << round << ", spread 8");
	}
}

BOOST_AUTO_TEST_CASE(RasterizeSdf_AGlyphThatFailsFailsAlone)
{
	const std::uint32_t a = index_of(U'A');
	const std::uint32_t dot = index_of(U'.');
	const std::vector<std::uint32_t> glyphs{ a, 1000000u, dot };
	const std::vector<fnt::sdf_glyph> result = fnt::rasterize_sdf(noto_sans(), glyphs, fnt::sdf_settings{});
	BOOST_REQUIRE_EQUAL(result.size(), 3u);
	BOOST_TEST(result[0].ok);
	BOOST_TEST(!result[1].ok);
	BOOST_TEST(result[1].glyph == 1000000u);
	BOOST_TEST(result[1].error.find("not in the font") != std::string::npos, result[1].error);
	BOOST_TEST(result[2].ok);

	// 'A' is about 31 + 2 * 6 px wide at 48 px, the dot about 7 + 2 * 6: a 30 px limit fails 'A' only.
	fnt::sdf_settings small;
	small.max_bitmap_px = 30;
	const std::vector<fnt::sdf_glyph> limited = fnt::rasterize_sdf(noto_sans(), std::vector<std::uint32_t>{ a, dot }, small);
	BOOST_REQUIRE_EQUAL(limited.size(), 2u);
	BOOST_TEST(!limited[0].ok);
	BOOST_TEST(limited[0].error.find("larger than 30") != std::string::npos, limited[0].error);
	BOOST_TEST_REQUIRE(limited[1].ok, limited[1].error);
	BOOST_TEST(limited[1].width <= 30);
	BOOST_TEST(limited[1].height <= 30);

	// 'A' has more than 3 points; a space has none and stays ok.
	fnt::sdf_settings few_points;
	few_points.max_outline_points = 3;
	const std::vector<fnt::sdf_glyph> capped =
		fnt::rasterize_sdf(noto_sans(), std::vector<std::uint32_t>{ a, index_of(U' ') }, few_points);
	BOOST_REQUIRE_EQUAL(capped.size(), 2u);
	BOOST_TEST(!capped[0].ok);
	BOOST_TEST(capped[0].error.find("more than 3") != std::string::npos, capped[0].error);
	BOOST_TEST_REQUIRE(capped[1].ok, capped[1].error);
	BOOST_TEST(capped[1].width == 0);
}

BOOST_AUTO_TEST_CASE(RasterizeSdf_BytesThatAreNotAFont_FailEveryGlyph)
{
	const std::vector<std::uint32_t> glyphs{ 1u, 2u, 3u };
	const std::vector<std::byte> text{ std::byte{ 'n' }, std::byte{ 'o' }, std::byte{ 't' }, std::byte{ ' ' }, std::byte{ 'a' },
		std::byte{ ' ' }, std::byte{ 'f' }, std::byte{ 'o' }, std::byte{ 'n' }, std::byte{ 't' } };
	for (const std::vector<std::byte>& bytes : { std::vector<std::byte>{}, text }) {
		const std::vector<fnt::sdf_glyph> result = fnt::rasterize_sdf(bytes, glyphs, fnt::sdf_settings{});
		BOOST_REQUIRE_EQUAL(result.size(), glyphs.size());
		for (const fnt::sdf_glyph& glyph : result) {
			BOOST_TEST(!glyph.ok);
			BOOST_TEST(!glyph.error.empty());
		}
	}
	BOOST_TEST(fnt::rasterize_sdf(noto_sans(), {}, fnt::sdf_settings{}).empty());
	BOOST_TEST(fnt::glyph_index(text, U'A') == 0u);
}

BOOST_AUTO_TEST_CASE(RasterizeSdf_SettingsOutOfRange_FailEveryGlyph)
{
	const std::vector<std::uint32_t> glyphs{ index_of(U'A'), index_of(U'B') };
	const auto refused = [&](const fnt::sdf_settings& settings, std::string_view field) {
		const std::vector<fnt::sdf_glyph> result = fnt::rasterize_sdf(noto_sans(), glyphs, settings);
		BOOST_REQUIRE_EQUAL(result.size(), glyphs.size());
		for (const fnt::sdf_glyph& glyph : result) {
			BOOST_TEST(!glyph.ok, field);
			BOOST_TEST(glyph.error.find(field) != std::string::npos, glyph.error);
		}
	};
	fnt::sdf_settings settings;
	settings.em_px = 0;
	refused(settings, "em_px");
	settings.em_px = fnt::sdf_max_em_px + 1;
	refused(settings, "em_px");
	refused(with_spread(fnt::sdf_min_spread_px - 1), "spread_px");
	refused(with_spread(fnt::sdf_max_spread_px + 1), "spread_px");
	settings = {};
	settings.max_bitmap_px = 0;
	refused(settings, "max_bitmap_px");
	settings.max_bitmap_px = fnt::sdf_max_bitmap_limit_px + 1;
	refused(settings, "max_bitmap_px");
	settings = {};
	settings.max_outline_points = 0;
	refused(settings, "max_outline_points");
	settings.max_outline_points = fnt::sdf_max_outline_points_limit + 1;
	refused(settings, "max_outline_points");
	settings = {};
	// The high 16 bits would ask FreeType for a named instance.
	settings.face_index = 0x10000;
	refused(settings, "face_index");
	// The edges of the ranges are accepted.
	for (const std::int32_t spread : { fnt::sdf_min_spread_px, fnt::sdf_max_spread_px }) {
		const std::vector<fnt::sdf_glyph> result = fnt::rasterize_sdf(noto_sans(), glyphs, with_spread(spread));
		BOOST_TEST(std::all_of(result.begin(), result.end(), [](const auto& glyph) { return glyph.ok; }), "spread " << spread);
	}
	// Noto Sans has one face.
	settings.face_index = 1;
	const std::vector<fnt::sdf_glyph> second_face = fnt::rasterize_sdf(noto_sans(), glyphs, settings);
	BOOST_TEST(std::none_of(second_face.begin(), second_face.end(), [](const auto& glyph) { return glyph.ok; }));
}

BOOST_AUTO_TEST_CASE(RasterizeSdf_CorruptedFont_FailsCleanlyAndTheSameEachTime)
{
	const std::vector<std::uint32_t> glyphs = fifty_letters();
	// The SDF renderer's time grows with the bitmap and the edges, and scrambled outlines can be huge: a small limit
	// keeps the test short; the limit itself is what bounds the work for a real font too.
	fnt::sdf_settings settings;
	settings.max_bitmap_px = 128;
	std::vector<std::vector<std::byte>> corrupted;
	{
		std::vector<std::byte> bytes = noto_sans();
		scramble(bytes, "glyf", 1u);
		corrupted.push_back(std::move(bytes));
	}
	{
		std::vector<std::byte> bytes = noto_sans();
		scramble(bytes, "loca", 2u);
		corrupted.push_back(std::move(bytes));
	}
	{
		// The table directory says more than the bytes hold.
		std::vector<std::byte> bytes = noto_sans();
		bytes.resize(bytes.size() / 2);
		corrupted.push_back(std::move(bytes));
	}
	for (std::size_t i = 0; i < corrupted.size(); ++i) {
		BOOST_TEST_CONTEXT("corruption " << i)
		{
			const std::vector<fnt::sdf_glyph> first = fnt::rasterize_sdf(corrupted[i], glyphs, settings);
			check_well_formed(first, glyphs, settings);
			const std::vector<fnt::sdf_glyph> again = fnt::rasterize_sdf(corrupted[i], glyphs, settings);
			BOOST_TEST(same(first, again));
		}
	}
}

BOOST_AUTO_TEST_SUITE_END()
