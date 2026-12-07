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
		std::vector<char32_t> codepoints;
		codepoints.reserve(50);
		for (char32_t c = U'A'; c <= U'Z'; ++c) {
			codepoints.push_back(c);
		}
		for (char32_t c = U'a'; c <= U'x'; ++c) {
			codepoints.push_back(c);
		}
		const std::vector<std::uint32_t> glyphs = fnt::glyph_indices(noto_sans(), codepoints);
		BOOST_REQUIRE_EQUAL(glyphs.size(), codepoints.size());
		BOOST_REQUIRE(std::none_of(glyphs.begin(), glyphs.end(), [](std::uint32_t glyph) { return glyph == 0; }));
		return glyphs;
	}

	// A minimal TrueType font built in memory (head, hhea, maxp, hmtx, loca, glyf; no cmap), for outlines no shipped
	// font has. Glyph records are big-endian bytes, as in the file.
	namespace ttf
	{
		struct point
		{
			std::int16_t x = 0;
			std::int16_t y = 0;
		};

		void put16(std::vector<std::byte>& out, std::uint32_t value)
		{
			out.push_back(static_cast<std::byte>(value >> 8 & 0xFF));
			out.push_back(static_cast<std::byte>(value & 0xFF));
		}

		void put32(std::vector<std::byte>& out, std::uint32_t value)
		{
			put16(out, value >> 16);
			put16(out, value & 0xFFFF);
		}

		// Every point on the curve; `overlap` sets OVERLAP_SIMPLE on the first flag (FT_OUTLINE_OVERLAP in FreeType).
		std::vector<std::byte> simple_glyph(const std::vector<std::vector<point>>& contours, bool overlap = false)
		{
			std::int16_t x_min = 0x7FFF;
			std::int16_t y_min = 0x7FFF;
			std::int16_t x_max = -0x8000;
			std::int16_t y_max = -0x8000;
			std::vector<point> points;
			std::vector<std::uint16_t> ends;
			for (const std::vector<point>& contour : contours) {
				for (const point& p : contour) {
					points.push_back(p);
					x_min = std::min(x_min, p.x);
					y_min = std::min(y_min, p.y);
					x_max = std::max(x_max, p.x);
					y_max = std::max(y_max, p.y);
				}
				ends.push_back(static_cast<std::uint16_t>(points.size() - 1));
			}
			std::vector<std::byte> out;
			put16(out, static_cast<std::uint16_t>(contours.size()));
			for (const std::int16_t value : { x_min, y_min, x_max, y_max }) {
				put16(out, static_cast<std::uint16_t>(value));
			}
			for (const std::uint16_t end : ends) {
				put16(out, end);
			}
			put16(out, 0);
			for (std::size_t i = 0; i < points.size(); ++i) {
				out.push_back(static_cast<std::byte>(i == 0 && overlap ? 0x41 : 0x01));
			}
			// No short or same flags: each coordinate is an int16 delta from the previous point.
			std::int32_t previous = 0;
			for (const point& p : points) {
				put16(out, static_cast<std::uint16_t>(static_cast<std::int16_t>(p.x - previous)));
				previous = p.x;
			}
			previous = 0;
			for (const point& p : points) {
				put16(out, static_cast<std::uint16_t>(static_cast<std::int16_t>(p.y - previous)));
				previous = p.y;
			}
			return out;
		}

		// A composite glyph of `parts`, each at offset 0.
		std::vector<std::byte> composite_glyph(const std::vector<std::uint16_t>& parts)
		{
			std::vector<std::byte> out;
			put16(out, 0xFFFF);
			for (int i = 0; i < 4; ++i) {
				put16(out, 0);
			}
			for (std::size_t i = 0; i < parts.size(); ++i) {
				// ARG_1_AND_2_ARE_WORDS | ARGS_ARE_XY_VALUES, MORE_COMPONENTS but on the last.
				put16(out, 0x0003 | (i + 1 < parts.size() ? 0x0020 : 0));
				put16(out, parts[i]);
				put16(out, 0);
				put16(out, 0);
			}
			return out;
		}

		std::vector<std::byte> font(const std::vector<std::vector<std::byte>>& glyphs, std::uint16_t units_per_em = 1000)
		{
			const auto count = static_cast<std::uint16_t>(glyphs.size());
			std::vector<std::byte> glyf;
			std::vector<std::byte> loca;
			for (const std::vector<std::byte>& glyph : glyphs) {
				put32(loca, static_cast<std::uint32_t>(glyf.size()));
				glyf.insert(glyf.end(), glyph.begin(), glyph.end());
				while (glyf.size() % 4 != 0) {
					glyf.push_back(std::byte{ 0 });
				}
			}
			put32(loca, static_cast<std::uint32_t>(glyf.size()));

			std::vector<std::byte> head;
			put32(head, 0x00010000);
			put32(head, 0x00010000);
			put32(head, 0);
			put32(head, 0x5F0F3CF5);
			put16(head, 0x000B);
			put16(head, units_per_em);
			for (int i = 0; i < 4; ++i) {
				put32(head, 0);
			}
			put16(head, 0);
			put16(head, 0);
			put16(head, units_per_em);
			put16(head, units_per_em);
			put16(head, 0);
			put16(head, 8);
			put16(head, 2);
			// Long loca offsets.
			put16(head, 1);
			put16(head, 0);

			std::vector<std::byte> hhea;
			put32(hhea, 0x00010000);
			put16(hhea, units_per_em * 4 / 5);
			put16(hhea, static_cast<std::uint16_t>(-static_cast<std::int16_t>(units_per_em / 5)));
			put16(hhea, 0);
			put16(hhea, units_per_em);
			for (int i = 0; i < 3; ++i) {
				put16(hhea, 0);
			}
			put16(hhea, 1);
			for (int i = 0; i < 7; ++i) {
				put16(hhea, 0);
			}
			put16(hhea, count);

			std::vector<std::byte> hmtx;
			for (std::uint16_t i = 0; i < count; ++i) {
				put16(hmtx, units_per_em);
				put16(hmtx, 0);
			}

			std::vector<std::byte> maxp;
			put32(maxp, 0x00010000);
			put16(maxp, count);
			for (int i = 0; i < 4; ++i) {
				put16(maxp, 0);
			}
			put16(maxp, 2);
			for (int i = 0; i < 8; ++i) {
				put16(maxp, 0);
			}

			// In tag order, as the directory wants.
			const std::pair<const char*, const std::vector<std::byte>*> tables[]{ { "glyf", &glyf }, { "head", &head },
				{ "hhea", &hhea }, { "hmtx", &hmtx }, { "loca", &loca }, { "maxp", &maxp } };
			constexpr std::uint16_t table_count = 6;
			std::vector<std::byte> out;
			put32(out, 0x00010000);
			put16(out, table_count);
			put16(out, 64);
			put16(out, 2);
			put16(out, table_count * 16 - 64);
			std::uint32_t offset = 12 + 16 * table_count;
			for (const auto& [tag, data] : tables) {
				for (int i = 0; i < 4; ++i) {
					out.push_back(static_cast<std::byte>(tag[i]));
				}
				put32(out, 0);
				put32(out, offset);
				put32(out, static_cast<std::uint32_t>(data->size()));
				offset += static_cast<std::uint32_t>((data->size() + 3) / 4 * 4);
			}
			for (const auto& [tag, data] : tables) {
				out.insert(out.end(), data->begin(), data->end());
				while (out.size() % 4 != 0) {
					out.push_back(std::byte{ 0 });
				}
			}
			return out;
		}

		std::vector<point> square(std::int16_t x, std::int16_t y, std::int16_t size)
		{
			return { { x, y }, { x, static_cast<std::int16_t>(y + size) }, { static_cast<std::int16_t>(x + size), static_cast<std::int16_t>(y + size) },
				{ static_cast<std::int16_t>(x + size), y } };
		}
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
	settings.max_contours = 0;
	refused(settings, "max_contours");
	settings.max_contours = fnt::sdf_max_contours_limit + 1;
	refused(settings, "max_contours");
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
	settings.max_outline_points = 256;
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
		// The table directory says more than the bytes hold: `head` and `glyf` lie past the cut, FreeType drops them.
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
	const std::vector<fnt::sdf_glyph> truncated = fnt::rasterize_sdf(corrupted[2], glyphs, settings);
	BOOST_TEST(std::any_of(truncated.begin(), truncated.end(), [](const auto& glyph) { return !glyph.ok; }));
}

BOOST_AUTO_TEST_CASE(GlyphIndices_AreTheSingleLookups)
{
	const std::vector<char32_t> codepoints{ U'A', U'g', U'.', U' ', U'\x4E2D' };
	const std::vector<std::uint32_t> glyphs = fnt::glyph_indices(noto_sans(), codepoints);
	BOOST_REQUIRE_EQUAL(glyphs.size(), codepoints.size());
	for (std::size_t i = 0; i < codepoints.size(); ++i) {
		BOOST_TEST(glyphs[i] == fnt::glyph_index(noto_sans(), codepoints[i]));
	}
	// Noto Sans has no CJK.
	BOOST_TEST(glyphs[4] == 0u);
	BOOST_TEST(glyphs[0] != 0u);
	const std::vector<std::uint32_t> refused = fnt::glyph_indices(noto_sans(), codepoints, 0x10000);
	BOOST_TEST(std::all_of(refused.begin(), refused.end(), [](std::uint32_t glyph) { return glyph == 0; }));
	BOOST_TEST(fnt::glyph_indices(noto_sans(), {}).empty());
}

BOOST_AUTO_TEST_CASE(RasterizeSdf_BuiltFont_RendersAPlainSquare)
{
	// The builder is right: a square renders, also with the overlap flag (FreeType keeps the "overlaps" property off).
	const std::vector<std::byte> font = ttf::font({ {}, ttf::simple_glyph({ ttf::square(100, 100, 600) }),
		ttf::simple_glyph({ ttf::square(100, 100, 400), ttf::square(300, 300, 400), ttf::square(200, 0, 400) }, true) });
	const std::vector<std::uint32_t> glyphs{ 0u, 1u, 2u };
	const std::vector<fnt::sdf_glyph> result = fnt::rasterize_sdf(font, glyphs, fnt::sdf_settings{});
	BOOST_REQUIRE_EQUAL(result.size(), 3u);
	BOOST_TEST(result[0].ok);
	BOOST_TEST(result[0].width == 0);
	for (std::size_t i = 1; i < 3; ++i) {
		BOOST_TEST_REQUIRE(result[i].ok, result[i].error);
		BOOST_TEST(result[i].width > 2 * fnt::sdf_settings{}.spread_px);
		BOOST_TEST(*std::max_element(result[i].pixels.begin(), result[i].pixels.end()) > 128);
	}
}

BOOST_AUTO_TEST_CASE(RasterizeSdf_ManyContours_FailOnTheContourCap)
{
	std::vector<std::vector<ttf::point>> triangles;
	for (std::int16_t i = 0; i < 300; ++i) {
		const auto x = static_cast<std::int16_t>(i % 20 * 40);
		const auto y = static_cast<std::int16_t>(i / 20 * 40);
		triangles.push_back({ { x, y }, { x, static_cast<std::int16_t>(y + 60) }, { static_cast<std::int16_t>(x + 60), y } });
	}
	const std::vector<std::byte> font = ttf::font({ {}, ttf::simple_glyph(triangles, true), ttf::simple_glyph({ ttf::square(0, 0, 500) }) });
	const std::vector<std::uint32_t> glyphs{ 1u, 2u };
	const std::vector<fnt::sdf_glyph> first = fnt::rasterize_sdf(font, glyphs, fnt::sdf_settings{});
	BOOST_REQUIRE_EQUAL(first.size(), 2u);
	BOOST_TEST(!first[0].ok);
	BOOST_TEST(first[0].error.find("300 contours, more than 256") != std::string::npos, first[0].error);
	BOOST_TEST(first[1].ok, first[1].error);
	BOOST_TEST(same(first, fnt::rasterize_sdf(font, glyphs, fnt::sdf_settings{})));
}

BOOST_AUTO_TEST_CASE(RasterizeSdf_ZigzagAcrossTheCorners_FailsOnTheWorkBudget)
{
	// 4096 points (the default cap) that jump between the corners of a 4 em box (204 px with the spread): half the
	// lines are diagonals whose box is the whole bitmap, about 9e7 px visited in all.
	const ttf::point corners[4]{ { 0, 0 }, { 4000, 4000 }, { 4000, 0 }, { 0, 4000 } };
	std::vector<ttf::point> zigzag;
	zigzag.reserve(4096);
	for (std::size_t i = 0; i < 4096; ++i) {
		zigzag.push_back(corners[i % 4]);
	}
	const std::vector<std::byte> font = ttf::font({ {}, ttf::simple_glyph({ zigzag }), ttf::simple_glyph({ ttf::square(0, 0, 4000) }) });
	const std::vector<std::uint32_t> glyphs{ 1u, 2u };
	const std::vector<fnt::sdf_glyph> first = fnt::rasterize_sdf(font, glyphs, fnt::sdf_settings{});
	BOOST_REQUIRE_EQUAL(first.size(), 2u);
	BOOST_TEST(!first[0].ok);
	BOOST_TEST(first[0].error.find("work budget") != std::string::npos, first[0].error);
	// The same box with four lines is well within it.
	BOOST_TEST_REQUIRE(first[1].ok, first[1].error);
	BOOST_TEST(first[1].width <= static_cast<std::int32_t>(fnt::sdf_settings{}.max_bitmap_px));
	BOOST_TEST(same(first, fnt::rasterize_sdf(font, glyphs, fnt::sdf_settings{})));
}

BOOST_AUTO_TEST_CASE(RasterizeSdf_DeepCompositeChain_FailsInBoundedSteps)
{
	// Glyph 1 is empty; glyph k (2..41) is glyph k-1 twice. Expanded, glyph 41 would be 2^40 loads: FreeType refuses
	// only a cycle, not depth or size, so the library walks the tree itself first.
	std::vector<std::vector<std::byte>> glyphs{ {}, {} };
	for (std::uint16_t k = 2; k <= 41; ++k) {
		glyphs.push_back(ttf::composite_glyph({ static_cast<std::uint16_t>(k - 1), static_cast<std::uint16_t>(k - 1) }));
	}
	const std::vector<std::byte> font = ttf::font(glyphs);
	// 5: depth 4, 31 parts; 8: depth 7, 255 parts; 9: 511 parts; 41: depth 40.
	const std::vector<std::uint32_t> requested{ 5u, 8u, 9u, 41u };
	const std::vector<fnt::sdf_glyph> first = fnt::rasterize_sdf(font, requested, fnt::sdf_settings{});
	BOOST_REQUIRE_EQUAL(first.size(), requested.size());
	BOOST_TEST_REQUIRE(first[0].ok, first[0].error);
	BOOST_TEST(first[0].width == 0);
	BOOST_TEST_REQUIRE(first[1].ok, first[1].error);
	BOOST_TEST(first[1].width == 0);
	BOOST_TEST(!first[2].ok);
	BOOST_TEST(first[2].error.find("more than 256 parts") != std::string::npos, first[2].error);
	BOOST_TEST(!first[3].ok);
	BOOST_TEST(first[3].error.find("nested deeper than 8") != std::string::npos, first[3].error);
	BOOST_TEST(same(first, fnt::rasterize_sdf(font, requested, fnt::sdf_settings{})));
}

BOOST_AUTO_TEST_SUITE_END()
