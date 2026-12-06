#include <snk/font_rasterizer/fnt_font_metrics.h>

#include <boost/test/unit_test.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

// #1652: the metrics table of the shipped Noto Sans, read by FreeType 2.13.3 with the GPOS kerning of snk_ftoption.h.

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

	const std::vector<rnd::codepoint_range>& default_charset()
	{
		static const std::vector<rnd::codepoint_range> ranges{ { 0x20, 0x7E }, { 0xA0, 0xFF }, { 0x400, 0x4FF }, { 0x2011, 0x2011 }, { 0x2013, 0x2014 },
			{ 0x2019, 0x2019 }, { 0x201C, 0x201E }, { 0x2026, 0x2026 }, { 0x202F, 0x202F }, { 0x2116, 0x2116 }, { 0xFFFD, 0xFFFD } };
		return ranges;
	}

	int kerning(const rnd::font_metrics_table& table, char32_t left, char32_t right)
	{
		return table.kerning_of(table.glyph_of(left), table.glyph_of(right));
	}
}

BOOST_AUTO_TEST_SUITE(FntFontMetrics)

BOOST_AUTO_TEST_CASE(NotoSans_HasTheMetricsOfItsFile)
{
	const auto start = std::chrono::steady_clock::now();
	const auto regular = fnt::build_font_metrics(read_font("NotoSans-Regular.ttf"), 0, default_charset());
	const auto bold = fnt::build_font_metrics(read_font("NotoSans-Bold.ttf"), 0, default_charset());
	const double milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
	// The time of the two tables, recorded in the issue (#1652); it does not decide the result.
	BOOST_TEST_MESSAGE("font metrics table of Noto Sans Regular and Bold: " << milliseconds << " ms together");
	BOOST_REQUIRE(regular);
	BOOST_REQUIRE(bold);
	for (const auto* table : { &*regular, &*bold }) {
		BOOST_TEST(table->units_per_em == 1000u);
		BOOST_TEST(table->glyphs.size() == 3884u);
		BOOST_TEST(table->ascent == 1069);
		BOOST_TEST(table->descent == -293);
		BOOST_TEST(table->line_gap == 0);
		BOOST_TEST(table->cmap.size() == 2965u);
		BOOST_TEST(!table->kerning.empty());
	}
	// The same glyph is the same index in both files; its advance is the font's.
	BOOST_TEST(regular->glyph_of(U'A') == 36u);
	BOOST_TEST(bold->glyph_of(U'A') == 36u);
	BOOST_TEST(regular->glyph(36)->advance == 639u);
	BOOST_TEST(bold->glyph(36)->advance == 692u);
	BOOST_TEST(regular->glyph_of(U'ё') != 0u);
	BOOST_TEST(regular->glyph_of(U'\u0000') == 0u);
}

BOOST_AUTO_TEST_CASE(Kerning_IsWhatFreeTypeAnswersForTheGposOfNotoSans)
{
	// The exact values of FreeType 2.13.3 with TT_CONFIG_OPTION_GPOS_KERNING, in font units (1000 per em): GPOS kerning works, v1 has kerning.
	// "AV" and "To" are kerned alike in both weights, the Cyrillic "Tu" differs, "Lya" has no pair (0: a pair of the font, not a gap in the table).
	const auto regular = fnt::build_font_metrics(read_font("NotoSans-Regular.ttf"), 0, default_charset());
	const auto bold = fnt::build_font_metrics(read_font("NotoSans-Bold.ttf"), 0, default_charset());
	BOOST_REQUIRE(regular);
	BOOST_REQUIRE(bold);
	BOOST_TEST(kerning(*regular, U'A', U'V') == -40);
	BOOST_TEST(kerning(*regular, U'T', U'o') == -70);
	BOOST_TEST(kerning(*regular, U'Т', U'у') == -20);
	BOOST_TEST(kerning(*regular, U'Л', U'я') == 0);
	BOOST_TEST(kerning(*bold, U'A', U'V') == -40);
	BOOST_TEST(kerning(*bold, U'T', U'o') == -70);
	BOOST_TEST(kerning(*bold, U'Т', U'у') == -8);
	BOOST_TEST(kerning(*bold, U'Л', U'я') == 0);
	// No pair for a space.
	BOOST_TEST(kerning(*regular, U' ', U'A') == 0);
	BOOST_TEST(regular->kerning.size() == 10928u);
	BOOST_TEST(bold->kerning.size() == 11022u);
	// Sorted by (left, right), as kerning_of needs.
	for (std::size_t i = 1; i < regular->kerning.size(); ++i) {
		const auto& before = regular->kerning[i - 1];
		const auto& now = regular->kerning[i];
		BOOST_REQUIRE(before.left < now.left || (before.left == now.left && before.right < now.right));
	}
}

BOOST_AUTO_TEST_CASE(Kerning_IsOnlyForTheCodepointsOfTheCharset_ButAdvanceIsForTheWholeFont)
{
	const std::vector<rnd::codepoint_range> latin{ { U'A', U'A' }, { U'V', U'V' } };
	const auto table = fnt::build_font_metrics(read_font("NotoSans-Regular.ttf"), 0, latin);
	BOOST_REQUIRE(table);
	BOOST_TEST(kerning(*table, U'A', U'V') == -40);
	BOOST_TEST(kerning(*table, U'T', U'o') == 0);
	BOOST_TEST(table->kerning.size() <= 4u);
	BOOST_TEST(table->glyph(table->glyph_of(U'T'))->advance == 556u);
	BOOST_TEST(table->glyphs.size() == 3884u);
}

BOOST_AUTO_TEST_CASE(NoTable_ForNoBytes_ForWhatIsNotAFont_ForAFaceThatIsNotThere)
{
	BOOST_TEST(!fnt::build_font_metrics({}, 0, default_charset()).has_value());
	const std::vector<std::byte> text{ std::byte{ 'n' }, std::byte{ 'o' }, std::byte{ 't' }, std::byte{ ' ' }, std::byte{ 'a' }, std::byte{ ' ' }, std::byte{ 'f' }, std::byte{ 'o' }, std::byte{ 'n' }, std::byte{ 't' } };
	BOOST_TEST(!fnt::build_font_metrics(text, 0, default_charset()).has_value());
	std::vector<std::byte> truncated = read_font("NotoSans-Regular.ttf");
	truncated.resize(64);
	BOOST_TEST(!fnt::build_font_metrics(truncated, 0, default_charset()).has_value());
	const std::vector<std::byte> whole = read_font("NotoSans-Regular.ttf");
	BOOST_TEST(!fnt::build_font_metrics(whole, 1, default_charset()).has_value());
	BOOST_TEST(!fnt::build_font_metrics(whole, 0xFFFFFFFFu, default_charset()).has_value());
}

BOOST_AUTO_TEST_SUITE_END()
