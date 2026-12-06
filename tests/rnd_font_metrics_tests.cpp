#include <boost/test/unit_test.hpp>
#include <snk/render/text/rnd_font_metrics.h>
#include <cstdint>

// The lookups of the font metrics table (US-68-E #1654, EPIC-68 section 4.1): the font adapter (US-68-C) fills it,
// the shaper and the layout read it. Binary search over sorted vectors: the edges and the missing values are the risk.

namespace {

rnd::glyph_metrics metrics(std::uint16_t advance, std::int16_t bearing_x = 0, std::int16_t bearing_y = 0,
	std::uint16_t width = 0, std::uint16_t height = 0)
{
	rnd::glyph_metrics result;
	result.advance = advance;
	result.bearing_x = bearing_x;
	result.bearing_y = bearing_y;
	result.width = width;
	result.height = height;
	return result;
}

constexpr char32_t k_el = U'\u041B';	// Cyrillic capital El
constexpr char32_t k_emoji = U'\U0001F600';

rnd::font_metrics_table sample_table()
{
	rnd::font_metrics_table table;
	table.units_per_em = 1000;
	table.ascent = 1069;
	table.descent = -293;
	table.line_gap = 0;
	table.glyphs = {
		metrics(600),	// .notdef
		metrics(260),	// space: draws nothing
		metrics(639, 0, 714, 639, 714),	// A
		metrics(652, 10, 714, 632, 714),	// V
		metrics(680, 17, 714, 646, 714),	// Cyrillic El
	};
	table.cmap = {
		{ U' ', 1 },
		{ U'A', 2 },
		{ U'V', 3 },
		{ k_el, 4 },
	};
	table.kerning = {
		{ 2, 3, -60 },
		{ 3, 2, -55 },
		{ 4, 2, -20 },
	};
	return table;
}

}

BOOST_AUTO_TEST_SUITE(RndFontMetricsTests)

BOOST_AUTO_TEST_CASE(GlyphOf_FindsEveryCodepoint_FirstAndLastToo)
{
	const rnd::font_metrics_table table = sample_table();
	BOOST_TEST(table.glyph_of(U' ') == 1u);
	BOOST_TEST(table.glyph_of(U'A') == 2u);
	BOOST_TEST(table.glyph_of(U'V') == 3u);
	BOOST_TEST(table.glyph_of(k_el) == 4u);
}

BOOST_AUTO_TEST_CASE(GlyphOf_ACodepointNotInTheFont_IsNotdef)
{
	const rnd::font_metrics_table table = sample_table();
	BOOST_TEST(table.glyph_of(U'\0') == 0u);	// before the first
	BOOST_TEST(table.glyph_of(U'B') == 0u);		// between two
	BOOST_TEST(table.glyph_of(k_emoji) == 0u);	// past the last
	BOOST_TEST(rnd::font_metrics_table{}.glyph_of(U'A') == 0u);
}

BOOST_AUTO_TEST_CASE(Glyph_InRange_GivesItsMetrics_PastTheEnd_GivesNull)
{
	const rnd::font_metrics_table table = sample_table();
	const rnd::glyph_metrics* notdef = table.glyph(0);
	BOOST_REQUIRE(notdef != nullptr);
	BOOST_TEST(notdef->advance == 600u);
	const rnd::glyph_metrics* last = table.glyph(4);
	BOOST_REQUIRE(last != nullptr);
	BOOST_TEST(last->bearing_x == 17);
	BOOST_TEST(last->width == 646u);
	BOOST_TEST(table.glyph(5) == nullptr);
	BOOST_TEST(rnd::font_metrics_table{}.glyph(0) == nullptr);
}

BOOST_AUTO_TEST_CASE(KerningOf_APair_IsItsValue_OrderMatters)
{
	const rnd::font_metrics_table table = sample_table();
	BOOST_TEST(table.kerning_of(2, 3) == -60);	// first
	BOOST_TEST(table.kerning_of(3, 2) == -55);
	BOOST_TEST(table.kerning_of(4, 2) == -20);	// last
}

BOOST_AUTO_TEST_CASE(KerningOf_APairNotInTheTable_IsZero)
{
	const rnd::font_metrics_table table = sample_table();
	BOOST_TEST(table.kerning_of(0, 0) == 0);	// before the first
	BOOST_TEST(table.kerning_of(2, 4) == 0);	// same left, another right
	BOOST_TEST(table.kerning_of(3, 4) == 0);	// between two
	BOOST_TEST(table.kerning_of(4, 3) == 0);	// past the last
	BOOST_TEST(rnd::font_metrics_table{}.kerning_of(2, 3) == 0);
}

BOOST_AUTO_TEST_SUITE_END()
