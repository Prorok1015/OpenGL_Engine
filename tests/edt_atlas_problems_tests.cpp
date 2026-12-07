#include <boost/test/unit_test.hpp>
#include "edt_atlas_problems.h"
#include "edt_font_window_model.h"
#include "text/rnd_glyph_atlas_gpu.h"
#include <string>
#include <vector>

// #1658: the rows of the Problems source `fonts.atlas`, and what the font window says about the atlas pages.

namespace
{
	res::tag font_tag(std::uint64_t id)
	{
		return id == 0 ? res::tag{} : res::tag{ "res://fonts/F" + std::to_string(id) + ".font.desc" };
	}

	std::vector<edt::problem> rows_of(const edt::problem_list& problems)
	{
		std::vector<edt::problem> rows;
		for (const edt::sourced_problem& item : problems.list()) {
			if (item.source == edt::atlas_problem_publisher::source) rows.push_back(item.item);
		}
		return rows;
	}
}

BOOST_AUTO_TEST_SUITE(EdtAtlasProblems)

BOOST_AUTO_TEST_CASE(AProblemOfTheAtlas_IsAWarningRowOfTheFontsFile)
{
	const std::vector<rnd::atlas_problem> items{ { 2, "the atlas is full" } };
	const auto rows = edt::atlas_problem_publisher::to_problems(items, font_tag);
	BOOST_REQUIRE_EQUAL(rows.size(), 1u);
	BOOST_TEST((rows[0].severity == edt::problem_severity::warning));
	BOOST_TEST(rows[0].file == "res://fonts/F2.font.desc");
	BOOST_TEST(rows[0].message == "the atlas is full");
}

BOOST_AUTO_TEST_CASE(TheSameReasonForOneFont_IsOneRow_AnotherFontIsAnother_AFontThatIsGoneHasNoFile)
{
	const std::vector<rnd::atlas_problem> items{ { 1, "full" }, { 1, "full" }, { 2, "full" }, { 0, "gone" } };
	const auto rows = edt::atlas_problem_publisher::to_problems(items, font_tag);
	BOOST_REQUIRE_EQUAL(rows.size(), 3u);
	BOOST_TEST(rows[2].file.empty());
}

BOOST_AUTO_TEST_CASE(TooManyRows_AreCut_WithOneNoteThatCountsTheRest)
{
	std::vector<rnd::atlas_problem> items;
	for (std::uint64_t i = 1; i <= edt::atlas_problem_publisher::k_max_rows + 5; ++i) items.push_back({ i, "no room" });
	const auto rows = edt::atlas_problem_publisher::to_problems(items, font_tag);
	BOOST_REQUIRE_EQUAL(rows.size(), edt::atlas_problem_publisher::k_max_rows + 1);
	BOOST_TEST((rows.back().severity == edt::problem_severity::note));
	BOOST_TEST(rows.back().message == "5 more atlas problems are not listed");
}

BOOST_AUTO_TEST_CASE(TheSourceFollowsTheGeneration_AndLeavesTheOtherSourcesAlone)
{
	edt::problem_list problems;
	problems.set("fonts.files", { edt::problem{} });
	edt::atlas_problem_publisher publisher;
	std::vector<rnd::atlas_problem> items{ { 1, "full" } };
	publisher.follow(problems, 1, items, font_tag);
	BOOST_TEST(rows_of(problems).size() == 1u);

	items.push_back({ 2, "full" });
	publisher.follow(problems, 1, items, font_tag);
	BOOST_TEST(rows_of(problems).size() == 1u);
	publisher.follow(problems, 2, items, font_tag);
	BOOST_TEST(rows_of(problems).size() == 2u);

	publisher.follow(problems, 3, {}, font_tag);
	BOOST_TEST(rows_of(problems).empty());
	BOOST_TEST(problems.size() == 1u);
}

BOOST_AUTO_TEST_CASE(AfterAClear_TheSameGenerationIsPublishedAgain)
{
	edt::problem_list problems;
	edt::atlas_problem_publisher publisher;
	const std::vector<rnd::atlas_problem> items{ { 1, "full" } };
	publisher.follow(problems, 4, items, font_tag);
	publisher.clear(problems);
	BOOST_TEST(rows_of(problems).empty());
	publisher.follow(problems, 4, items, font_tag);
	BOOST_TEST(rows_of(problems).size() == 1u);
}

BOOST_AUTO_TEST_CASE(OneRowLeftOut_IsToldInTheSingular)
{
	std::vector<rnd::atlas_problem> items;
	for (std::uint64_t i = 1; i <= edt::atlas_problem_publisher::k_max_rows + 1; ++i) items.push_back({ i, "no room" });
	const auto rows = edt::atlas_problem_publisher::to_problems(items, font_tag);
	BOOST_TEST(rows.back().message == "1 more atlas problem is not listed");
}

BOOST_AUTO_TEST_CASE(ClearTakesOnlyItsOwnRowsAway)
{
	edt::problem_list problems;
	problems.set("fonts.files", { edt::problem{} });
	edt::atlas_problem_publisher publisher;
	publisher.follow(problems, 1, std::vector<rnd::atlas_problem>{ { 1, "full" } }, font_tag);
	publisher.clear(problems);
	BOOST_TEST(rows_of(problems).empty());
	BOOST_TEST(problems.size() == 1u);
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_AUTO_TEST_SUITE(EdtFontWindowAtlas)

BOOST_AUTO_TEST_CASE(TheSelectedPage_StaysInsideThePagesTheAtlasHasNow)
{
	edt::font_window_model model(res::tag{ "res://fonts/A.font.desc" });
	model.select_page(5);
	BOOST_TEST(model.selected_page(3) == 2u);
	BOOST_TEST(model.selected_page(8) == 5u);
	BOOST_TEST(model.selected_page(0) == 0u);
}

BOOST_AUTO_TEST_CASE(ThePageTextureAndTheCaption_AreWhatTheWindowShows)
{
	BOOST_TEST(edt::font_window_model::atlas_page_tag(3).view() == "memory://glyph_atlas/page_3");
	for (std::uint32_t page : { 0u, 1u, 7u }) {
		BOOST_TEST(edt::font_window_model::atlas_page_tag(page).view() == rnd::glyph_atlas_gpu_pages::page_tag(page).view());
	}
	BOOST_TEST(edt::font_window_model::atlas_text(0, 2048, 0) == "no glyph has been rasterized yet");
	BOOST_TEST(edt::font_window_model::atlas_text(2, 2048, 3 * 1024 * 1024 + 512 * 1024) == "2 pages of 2048 px, 3.5 MiB; SDF, red channel");
	BOOST_TEST(edt::font_window_model::atlas_text(1, 1024, 1024 * 1024) == "1 page of 1024 px, 1.0 MiB; SDF, red channel");
}

BOOST_AUTO_TEST_SUITE_END()
