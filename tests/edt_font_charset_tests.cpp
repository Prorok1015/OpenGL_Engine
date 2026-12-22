#include <boost/test/unit_test.hpp>
#include "edt_font_charset.h"
#include "edt_font_window_model.h"
#include "edt_font_problems.h"
#include <map>
#include <memory>
#include <string>
#include <vector>

// #1658: the charset of a font.desc against the glyphs of the font and its fallbacks, and the Problems row it gives.

namespace
{
	res::tag tag_of(const std::string& name)
	{
		return res::tag{ "res://fonts/" + name + ".font.desc" };
	}

	std::shared_ptr<const rnd::font_resource> make_font(const res::tag& tag, std::vector<char32_t> has, std::vector<rnd::codepoint_range> charset,
		std::vector<res::tag> fallback = {}, std::uint64_t generation = 1)
	{
		auto metrics = std::make_shared<rnd::font_metrics_table>();
		std::uint32_t glyph = 1;
		for (const char32_t codepoint : has) {
			metrics->cmap.push_back({ codepoint, glyph++ });
		}
		return std::make_shared<rnd::font_resource>(tag, nullptr, metrics, std::move(fallback), 1.f, generation, res::tag{}, 0, std::move(charset));
	}

	rnd::font_lookup lookup_of(std::map<std::string, std::shared_ptr<const rnd::font_resource>> fonts)
	{
		return [fonts = std::move(fonts)](const res::tag& tag) {
			const auto it = fonts.find(std::string(tag.view()));
			return it == fonts.end() ? nullptr : it->second;
		};
	}
}

BOOST_AUTO_TEST_SUITE(EdtFontCharset)

BOOST_AUTO_TEST_CASE(ACharsetTheFontCovers_HasNothingMissing)
{
	const res::tag tag = tag_of("full");
	const auto font = make_font(tag, { U'a', U'b', U'c' }, { { U'a', U'c' } });
	const auto report = edt::font_charset_report_of(tag, lookup_of({ { std::string(tag.view()), font } }));
	BOOST_TEST(report.requested == 3u);
	BOOST_TEST(report.missing_count == 0u);
	BOOST_TEST(report.missing.empty());
	BOOST_TEST(!report.chain_cut);
}

BOOST_AUTO_TEST_CASE(CodepointsWithoutAGlyph_AreTold_AsRuns)
{
	const res::tag tag = tag_of("holes");
	const auto font = make_font(tag, { U'a', U'e' }, { { U'a', U'f' } });
	const auto report = edt::font_charset_report_of(tag, lookup_of({ { std::string(tag.view()), font } }));
	BOOST_TEST(report.requested == 6u);
	BOOST_TEST(report.missing_count == 4u);
	BOOST_REQUIRE_EQUAL(report.missing.size(), 2u);
	BOOST_TEST((report.missing[0] == rnd::codepoint_range{ U'b', U'd' }));
	BOOST_TEST((report.missing[1] == rnd::codepoint_range{ U'f', U'f' }));
	BOOST_TEST(edt::codepoint_ranges_text(report.missing) == "U+0062-0064, U+0066");
}

BOOST_AUTO_TEST_CASE(AGlyphOfAFallback_IsNotMissing_AndTheChainIsListed)
{
	const res::tag head = tag_of("head");
	const res::tag spare = tag_of("spare");
	const auto font = make_font(head, { U'a' }, { { U'a', U'c' } }, { spare });
	const auto other = make_font(spare, { U'b', U'c' }, { { U'a', U'a' } });
	const auto report = edt::font_charset_report_of(head, lookup_of({ { std::string(head.view()), font }, { std::string(spare.view()), other } }));
	BOOST_TEST(report.missing_count == 0u);
	BOOST_REQUIRE_EQUAL(report.chain.size(), 2u);
	BOOST_TEST(report.chain[1].view() == spare.view());
}

BOOST_AUTO_TEST_CASE(AFontThatIsNotLoaded_HasAnEmptyReport)
{
	const auto report = edt::font_charset_report_of(tag_of("none"), lookup_of({}));
	BOOST_TEST(report.requested == 0u);
	BOOST_TEST(report.chain.empty());
}

BOOST_AUTO_TEST_CASE(ALongList_IsCutWithTheCountOfTheRest)
{
	std::vector<rnd::codepoint_range> runs;
	for (char32_t c = 0x100; c < 0x100 + 20; c += 2) runs.push_back({ c, c });
	const std::string text = edt::codepoint_ranges_text(runs, 3);
	BOOST_TEST(text == "U+0100, U+0102, U+0104, ... 7 more");
}

BOOST_AUTO_TEST_CASE(TheProblemsRow_NamesTheMissingOnes_AndIsLeftOutForACutChain)
{
	const res::tag head = tag_of("row");
	const res::tag spare = tag_of("late");
	edt::font_load load;
	load.font = make_font(head, { U'a' }, { { U'a', U'b' } });
	const auto rows = edt::font_problem_publisher::to_problems(head, load, [&](const res::tag&) { return load.font; });
	BOOST_REQUIRE_EQUAL(rows.size(), 1u);
	BOOST_TEST((rows[0].severity == edt::problem_severity::warning));
	BOOST_TEST(rows[0].code == "charset_without_glyphs");
	BOOST_TEST(rows[0].message == "/charset: 1 of 2 codepoints have no glyph in the font or its fallbacks: U+0062");

	edt::font_load cut;
	cut.font = make_font(head, { U'a' }, { { U'a', U'b' } }, { spare });
	const auto cut_rows = edt::font_problem_publisher::to_problems(head, cut, [&](const res::tag& tag) {
		return tag == head ? cut.font : nullptr;
	});
	BOOST_TEST(!cut_rows.empty());
	for (const auto& row : cut_rows) {
		BOOST_TEST(row.code != "charset_without_glyphs");
	}
}

BOOST_AUTO_TEST_CASE(ACycleInTheChain_IsCut_AndTheGlyphsOfTheFontsMetAreStillCounted)
{
	const res::tag a = tag_of("ring_a");
	const res::tag b = tag_of("ring_b");
	const auto first = make_font(a, { U'a' }, { { U'a', U'b' } }, { b });
	const auto second = make_font(b, { U'b' }, { { U'a', U'a' } }, { a });
	const auto report = edt::font_charset_report_of(a, lookup_of({ { std::string(a.view()), first }, { std::string(b.view()), second } }));
	BOOST_TEST(report.chain_cut);
	BOOST_TEST(report.chain.size() == 2u);
	BOOST_TEST(report.missing_count == 0u);
}

BOOST_AUTO_TEST_CASE(AChainLongerThanTheLimit_IsCut_AndAGlyphOnlyPastTheCutStaysMissing)
{
	std::map<std::string, std::shared_ptr<const rnd::font_resource>> fonts;
	const std::size_t count = rnd::k_max_font_chain + 2;
	for (std::size_t i = 0; i < count; ++i) {
		const res::tag tag = tag_of("link" + std::to_string(i));
		std::vector<res::tag> next;
		if (i + 1 < count) next.push_back(tag_of("link" + std::to_string(i + 1)));
		fonts[std::string(tag.view())] = make_font(tag, i == count - 1 ? std::vector<char32_t>{ U'z' } : std::vector<char32_t>{},
			i == 0 ? std::vector<rnd::codepoint_range>{ { U'z', U'z' } } : std::vector<rnd::codepoint_range>{}, std::move(next));
	}
	const auto report = edt::font_charset_report_of(tag_of("link0"), lookup_of(std::move(fonts)));
	BOOST_TEST(report.chain_cut);
	BOOST_TEST(report.chain.size() == rnd::k_max_font_chain);
	BOOST_TEST(report.missing_count == 1u);
}

BOOST_AUTO_TEST_CASE(ARangeEndingAtTheLastCodepoint_IsWalkedOnce_NotForever)
{
	const res::tag tag = tag_of("top");
	const auto font = make_font(tag, { char32_t{ 0x10FFFF } }, { { char32_t{ 0x10FFFE }, char32_t{ 0x10FFFF } } });
	const auto report = edt::font_charset_report_of(tag, lookup_of({ { std::string(tag.view()), font } }));
	BOOST_TEST(report.requested == 2u);
	BOOST_TEST(report.missing_count == 1u);
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_AUTO_TEST_SUITE(EdtFontWindowModel)

BOOST_AUTO_TEST_CASE(AFontNotLoaded_SaysNothing_ThenReportsOnceItIs)
{
	const res::tag tag = tag_of("late");
	edt::font_window_model model(tag);
	BOOST_TEST(model.update(lookup_of({})));
	BOOST_TEST(!model.loaded());
	BOOST_TEST(model.summary().empty());

	const auto font = make_font(tag, { U'a' }, { { U'a', U'b' } });
	const auto lookup = lookup_of({ { std::string(tag.view()), font } });
	BOOST_TEST(model.update(lookup));
	BOOST_TEST(model.loaded());
	BOOST_TEST(model.summary() == "1 of 2 codepoints have no glyph in the font or its fallbacks: U+0062");
	BOOST_TEST(!model.update(lookup));
}

BOOST_AUTO_TEST_CASE(ACutChain_SaysAFontPastTheCutMayHaveTheMissingOnes)
{
	const res::tag head = tag_of("cut");
	const res::tag later = tag_of("later");
	edt::font_window_model model(head);
	const auto font = make_font(head, { U'a' }, { { U'a', U'b' } }, { later });
	BOOST_TEST(model.update(lookup_of({ { std::string(head.view()), font } })));
	BOOST_TEST(model.report().chain_cut);
	BOOST_TEST(model.summary().find("the chain is cut") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AReloadedFont_IsReportedAgain)
{
	const res::tag tag = tag_of("again");
	edt::font_window_model model(tag);
	const auto first = make_font(tag, { U'a' }, { { U'a', U'b' } }, {}, 1);
	BOOST_TEST(model.update(lookup_of({ { std::string(tag.view()), first } })));
	const auto second = make_font(tag, { U'a', U'b' }, { { U'a', U'b' } }, {}, 2);
	BOOST_TEST(model.update(lookup_of({ { std::string(tag.view()), second } })));
	BOOST_TEST(model.summary() == "no glyph is missing");
}

BOOST_AUTO_TEST_SUITE_END()
