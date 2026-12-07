#include <boost/test/unit_test.hpp>
#include "rnd_test_fonts.hpp"
#include <snk/model_codec/res_tag.h>
#include <snk/render/text/rnd_basic_shaper.h>
#include <snk/render/text/rnd_text_layout.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <memory_resource>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

// rnd::basic_shaper (US-68-E #1654, EPIC-68 section 4.4) over metrics tables made by hand: no font file, no FreeType.

namespace {

bool same(float a, float b)
{
	return std::fabs(a - b) <= 1e-5f * std::max(1.0f, std::fabs(b));
}

struct shaper_fixture
{
	const res::tag a{ "memory://t/a.font.desc" };
	const res::tag b{ "memory://t/b.font.desc" };
	std::unordered_map<res::tag, rnd::font_state> fonts;
	rnd::basic_shaper shaper{ [this](const res::tag& tag) {
		const auto it = fonts.find(tag);
		return it != fonts.end() ? it->second : rnd::font_state{};
	} };
	std::vector<res::tag> chain;

	void set(const res::tag& tag, const test_fonts::font_spec& spec)
	{
		fonts[tag] = rnd::font_state{ test_fonts::make_font(tag, spec), false };
		if (std::ranges::find(chain, tag) == chain.end()) chain.push_back(tag);
	}

	void set_loading(const res::tag& tag)
	{
		fonts[tag] = rnd::font_state{ nullptr, true };
		if (std::ranges::find(chain, tag) == chain.end()) chain.push_back(tag);
	}

	void set_failed(const res::tag& tag)
	{
		fonts[tag] = rnd::font_state{ nullptr, false };
		if (std::ranges::find(chain, tag) == chain.end()) chain.push_back(tag);
	}

	rnd::shape_params params() const { return rnd::shape_params{ chain }; }

	std::vector<rnd::shaped_glyph> shape(std::string_view text, rnd::shape_status expected = rnd::shape_status::ok)
	{
		std::pmr::vector<rnd::shaped_glyph> out;
		const rnd::shape_status status = shaper.shape(text, params(), out);
		BOOST_TEST(static_cast<int>(status) == static_cast<int>(expected));
		return { out.begin(), out.end() };
	}
};

test_fonts::font_spec latin()
{
	test_fonts::font_spec spec;
	spec.glyphs = { { U'A', 600 }, { U'B', 700 }, { U'V', 650 } };
	spec.kerning = { { U'A', U'V', -80 } };
	return spec;
}

}

BOOST_FIXTURE_TEST_SUITE(RndBasicShaperTests, shaper_fixture)

BOOST_AUTO_TEST_CASE(Glyphs_ComeFromTheCmap_WithAdvancesInEm_AndSourceBytesAsClusters)
{
	set(a, latin());
	const auto glyphs = shape("AB");
	BOOST_REQUIRE(glyphs.size() == 2u);
	BOOST_TEST(glyphs[0].font_index == 0u);
	BOOST_TEST(glyphs[0].glyph_index == 1u);
	BOOST_TEST(same(glyphs[0].advance, 0.6f));
	BOOST_TEST(glyphs[0].cluster == 0u);
	BOOST_TEST(glyphs[1].glyph_index == 2u);
	BOOST_TEST(same(glyphs[1].advance, 0.7f));
	BOOST_TEST(glyphs[1].cluster == 1u);
	BOOST_TEST(!glyphs[0].unsafe_to_break);
}

BOOST_AUTO_TEST_CASE(AppendsToTheCallersBuffer_KeepingWhatIsThere)
{
	set(a, latin());
	std::pmr::vector<rnd::shaped_glyph> out(1);
	BOOST_TEST(static_cast<int>(shaper.shape("A", params(), out)) == static_cast<int>(rnd::shape_status::ok));
	BOOST_REQUIRE(out.size() == 2u);
	BOOST_TEST(out[1].glyph_index == 1u);
	BOOST_TEST(same(out[1].advance, 0.6f));
}

BOOST_AUTO_TEST_CASE(Fallback_TakesTheGlyphFromTheNextFont_InThatFontsOwnEm)
{
	set(a, latin());
	test_fonts::font_spec cyrillic;
	cyrillic.units_per_em = 2048;
	cyrillic.glyphs = { { 0x0416, 1024 } };
	set(b, cyrillic);
	const auto glyphs = shape("A\xD0\x96");
	BOOST_REQUIRE(glyphs.size() == 2u);
	BOOST_TEST(glyphs[1].font_index == 1u);
	BOOST_TEST(glyphs[1].glyph_index == 1u);
	BOOST_TEST(same(glyphs[1].advance, 0.5f));
	BOOST_TEST(glyphs[1].cluster == 1u);
}

BOOST_AUTO_TEST_CASE(ACharacterNoFontHas_IsTheNotdefOfTheFirstFont)
{
	set(a, latin());
	set(b, test_fonts::font_spec{});
	const auto glyphs = shape("Z");
	BOOST_REQUIRE(glyphs.size() == 1u);
	BOOST_TEST(glyphs[0].font_index == 0u);
	BOOST_TEST(glyphs[0].glyph_index == 0u);
	BOOST_TEST(same(glyphs[0].advance, test_fonts::k_notdef_advance / 1000.0f));
}

BOOST_AUTO_TEST_CASE(AFontThatFailedToLoad_IsPassedOver_TheNotdefComesFromTheFirstLoadedOne)
{
	set_failed(a);
	set(b, latin());
	const auto glyphs = shape("AZ");
	BOOST_REQUIRE(glyphs.size() == 2u);
	BOOST_TEST(glyphs[0].font_index == 1u);
	BOOST_TEST(glyphs[0].glyph_index == 1u);
	BOOST_TEST(glyphs[1].font_index == 1u);
	BOOST_TEST(glyphs[1].glyph_index == 0u);
}

BOOST_AUTO_TEST_CASE(NoFontLoaded_IsOk_WithNoGlyphs)
{
	set_failed(a);
	BOOST_TEST(shape("AB").empty());
}

BOOST_AUTO_TEST_CASE(AFontStillLoading_IsNotReady_AndAppendsNothing)
{
	set(a, latin());
	set_loading(b);
	std::pmr::vector<rnd::shaped_glyph> out(1);
	BOOST_TEST(static_cast<int>(shaper.shape("AB", params(), out)) == static_cast<int>(rnd::shape_status::not_ready));
	BOOST_TEST(out.size() == 1u);
	rnd::font_line_metrics metrics;
	BOOST_TEST(static_cast<int>(shaper.line_metrics(params(), metrics))
		== static_cast<int>(rnd::shape_status::not_ready));
}

BOOST_AUTO_TEST_CASE(Kerning_MovesTheLeftGlyphsAdvance)
{
	set(a, latin());
	const auto glyphs = shape("AVA");
	BOOST_REQUIRE(glyphs.size() == 3u);
	BOOST_TEST(same(glyphs[0].advance, 0.6f - 0.08f));
	BOOST_TEST(same(glyphs[1].advance, 0.65f));
	BOOST_TEST(glyphs[1].unsafe_to_break);
	BOOST_TEST(!glyphs[2].unsafe_to_break);
}

// The kerning of A and V sits in A's advance: a line that ends after A must not keep it.
BOOST_AUTO_TEST_CASE(ABreakInsideAKernedPair_LeavesNoKerningAtTheEndOfTheLine)
{
	set(a, latin());
	rnd::text_layout_params params;
	params.text = "AV";
	params.font_chain = chain;
	params.size = 10.0f;
	params.box = { 7.0f, 0.0f };
	params.wrap = rnd::text_wrap::character;
	const rnd::glyph_run left = rnd::layout_text(params, shaper, std::pmr::get_default_resource());
	params.align_h = rnd::text_align_h::right;
	const rnd::glyph_run right = rnd::layout_text(params, shaper, std::pmr::get_default_resource());
	BOOST_REQUIRE(left.lines == 2u);
	BOOST_REQUIRE(!left.quads.empty());
	BOOST_REQUIRE(!right.quads.empty());
	BOOST_TEST(left.quads[0].line == 0u);
	BOOST_TEST(same(right.quads[0].position.x - left.quads[0].position.x, 7.0f - 6.0f));
}

BOOST_AUTO_TEST_CASE(Kerning_IsNotAppliedAcrossFonts)
{
	set(a, latin());
	// Font b kerns its glyphs 1 and 2; glyph 1 of font a followed by glyph 2 of font b is no pair of either font.
	test_fonts::font_spec other;
	other.glyphs = { { U'x', 500 }, { U'y', 500 } };
	other.kerning = { { U'x', U'y', -300 } };
	set(b, other);
	const auto glyphs = shape("Ay");
	BOOST_REQUIRE(glyphs.size() == 2u);
	BOOST_TEST(glyphs[1].font_index == 1u);
	BOOST_TEST(glyphs[1].glyph_index == 2u);
	BOOST_TEST(same(glyphs[0].advance, 0.6f));
}

BOOST_AUTO_TEST_CASE(DecomposedYoAndShortI_AreDrawnWithThePrecomposedGlyph_TheClusterIsTheBase)
{
	set(a, test_fonts::alphabet_font(500, 250));
	struct pair
	{
		std::string_view text;
		char32_t composed;
	};
	const pair pairs[] = {
		{ "\xD0\xB5\xCC\x88", 0x0451 },
		{ "\xD0\x95\xCC\x88", 0x0401 },
		{ "\xD0\xB8\xCC\x86", 0x0439 },
		{ "\xD0\x98\xCC\x86", 0x0419 },
	};
	const test_fonts::font_spec spec = test_fonts::alphabet_font(500, 250);
	for (const pair& each : pairs) {
		std::string text = "a";
		text += each.text;
		const auto glyphs = shape(text);
		BOOST_REQUIRE(glyphs.size() == 2u);
		BOOST_TEST(glyphs[1].glyph_index == test_fonts::glyph_index_of(spec, each.composed));
		BOOST_TEST(glyphs[1].cluster == 1u);
	}
}

BOOST_AUTO_TEST_CASE(WithoutThePrecomposedGlyph_TheBaseAndTheMarkStay_InOneCluster)
{
	test_fonts::font_spec spec;
	spec.glyphs = { { 0x0435, 500 }, { 0x0308, 0, 0, 0, 0, 0 } };
	set(a, spec);
	const auto glyphs = shape("\xD0\xB5\xCC\x88");
	BOOST_REQUIRE(glyphs.size() == 2u);
	BOOST_TEST(glyphs[0].glyph_index == 1u);
	BOOST_TEST(glyphs[1].glyph_index == 2u);
	BOOST_TEST(glyphs[0].cluster == 0u);
	BOOST_TEST(glyphs[1].cluster == 0u);
}

BOOST_AUTO_TEST_CASE(OtherCombiningMarks_JoinTheClusterOfTheirBase)
{
	set(a, latin());
	const auto glyphs = shape("A\xCC\x81" "B");
	BOOST_REQUIRE(glyphs.size() == 3u);
	BOOST_TEST(glyphs[1].glyph_index == 0u);
	BOOST_TEST(glyphs[1].cluster == 0u);
	BOOST_TEST(glyphs[2].cluster == 3u);
}

BOOST_AUTO_TEST_CASE(TwoMarksOnOneBase_AreOneCluster)
{
	set(a, latin());
	const auto glyphs = shape("A\xCC\x81\xCC\x82" "B");
	BOOST_REQUIRE(glyphs.size() == 4u);
	BOOST_TEST(glyphs[1].cluster == 0u);
	BOOST_TEST(glyphs[2].cluster == 0u);
	BOOST_TEST(glyphs[3].cluster == 5u);
}

// The layout takes a cluster that starts with a space for a space that hangs at the end of a line.
BOOST_AUTO_TEST_CASE(AMarkAtTheStart_OrAfterASpaceOrAControl_IsAClusterOfItsOwn)
{
	set(a, latin());
	const auto first = shape("\xCC\x81" "A");
	BOOST_REQUIRE(first.size() == 2u);
	BOOST_TEST(first[0].cluster == 0u);
	BOOST_TEST(first[1].cluster == 2u);

	const auto after_space = shape(" \xCC\x81");
	BOOST_REQUIRE(after_space.size() == 2u);
	BOOST_TEST(after_space[0].cluster == 0u);
	BOOST_TEST(after_space[1].cluster == 1u);

	const auto after_newline = shape("\n\xCC\x81");
	BOOST_REQUIRE(after_newline.size() == 2u);
	BOOST_TEST(after_newline[1].cluster == 1u);
}

BOOST_AUTO_TEST_CASE(InvalidUtf8_IsOneReplacementPerMaximalInvalidSubpart)
{
	test_fonts::font_spec spec = latin();
	spec.glyphs.push_back({ 0xFFFD, 900 });
	set(a, spec);
	const auto cut = shape("\xE2\x82" "A");
	BOOST_REQUIRE(cut.size() == 2u);
	BOOST_TEST(cut[0].glyph_index == test_fonts::glyph_index_of(spec, 0xFFFD));
	BOOST_TEST(cut[1].cluster == 2u);
	BOOST_TEST(shape("\xED\xA0\x80").size() == 3u);
}

BOOST_AUTO_TEST_CASE(LineMetrics_AreOfTheFirstLoadedFont_InItsEm)
{
	set_failed(a);
	test_fonts::font_spec spec = latin();
	spec.units_per_em = 2000;
	spec.ascent = 1600;
	spec.descent = -400;
	spec.line_gap = 200;
	set(b, spec);
	rnd::font_line_metrics metrics;
	BOOST_TEST(static_cast<int>(shaper.line_metrics(params(), metrics)) == static_cast<int>(rnd::shape_status::ok));
	BOOST_TEST(same(metrics.ascent, 0.8f));
	BOOST_TEST(same(metrics.descent, 0.2f));
	BOOST_TEST(same(metrics.line_gap, 0.1f));
}

BOOST_AUTO_TEST_CASE(Box_IsTheGlyphsBoxInEm_ZeroPastTheTableOrTheChain)
{
	test_fonts::font_spec spec;
	spec.units_per_em = 2000;
	spec.glyphs = { { U'A', 1200, 800, 1400, 100, 1400 } };
	set(a, spec);
	const rnd::glyph_box box = shaper.box(params(), 0, 1);
	BOOST_TEST(same(box.bearing.x, 0.05f));
	BOOST_TEST(same(box.bearing.y, 0.7f));
	BOOST_TEST(same(box.extent.x, 0.4f));
	BOOST_TEST(same(box.extent.y, 0.7f));
	BOOST_TEST(same(shaper.box(params(), 0, 99).extent.x, 0.0f));
	BOOST_TEST(same(shaper.box(params(), 5, 1).extent.x, 0.0f));
}

BOOST_AUTO_TEST_CASE(LatinAndCyrillicPangrams_ThroughTheLayout_TheWidthIsTheAdvances)
{
	set(a, test_fonts::alphabet_font(500, 250));
	const std::pair<std::string_view, int> pangrams[] = {
		{ "The quick brown fox jumps over the lazy dog", 8 },
		{ "\xD0\xA1\xD1\x8A\xD0\xB5\xD1\x88\xD1\x8C \xD0\xB6\xD0\xB5 \xD0\xB5\xD1\x89\xD1\x91", 2 },
	};
	for (const auto& [text, spaces] : pangrams) {
		rnd::text_layout_params params;
		params.text = text;
		params.font_chain = chain;
		params.size = 10.0f;
		const rnd::glyph_run run = rnd::layout_text(params, shaper, std::pmr::get_default_resource());
		BOOST_TEST(static_cast<int>(run.status) == static_cast<int>(rnd::layout_status::ok));
		BOOST_TEST(run.lines == 1u);
		const std::size_t letters = run.quads.size();
		const float width = static_cast<float>(letters) * 0.5f + static_cast<float>(spaces) * 0.25f;
		BOOST_TEST(same(run.bounds.x, width * 10.0f));
		BOOST_TEST(same(run.bounds.y, (0.8f + 0.2f) * 10.0f));
	}
}

BOOST_AUTO_TEST_SUITE_END()
