#include <boost/test/unit_test.hpp>
#include "edt_asset_selection.h"
#include <algorithm>
#include <filesystem>
#include <initializer_list>
#include <string>
#include <vector>

// #1209: the rows picked in the asset browser, without ImGui: a plain click, Ctrl toggles, Shift spans from the anchor.

namespace {

const std::vector<std::string> k_rows{ "kit", "levels", "a.desc", "b.desc", "c.desc", "d.desc" };

std::vector<std::string> picked(const edt::asset_selection& selection)
{
	return selection.items();
}

}

BOOST_AUTO_TEST_SUITE(EdtAssetSelection)

BOOST_AUTO_TEST_CASE(APlainClick_PicksThatRowAlone_AndMovesTheAnchor)
{
	edt::asset_selection selection;
	BOOST_TEST(selection.empty());
	BOOST_TEST(selection.primary().empty());
	selection.click(2, false, false, k_rows);
	selection.click(0, false, false, k_rows);
	BOOST_TEST((picked(selection) == std::vector<std::string>{ "kit" }));
	BOOST_TEST(selection.primary() == "kit");
	BOOST_TEST(selection.anchor() == "kit");
}

BOOST_AUTO_TEST_CASE(ACtrlClick_TogglesTheRow_TheAnchorFollows)
{
	edt::asset_selection selection;
	selection.click(2, false, false, k_rows);
	selection.click(4, true, false, k_rows);
	BOOST_TEST((picked(selection) == std::vector<std::string>{ "a.desc", "c.desc" }));
	BOOST_TEST(selection.primary() == "c.desc");
	BOOST_TEST(selection.anchor() == "c.desc");

	selection.click(4, true, false, k_rows);
	BOOST_TEST((picked(selection) == std::vector<std::string>{ "a.desc" }));
	BOOST_TEST(selection.primary() == "a.desc", "the row taken out is no longer the primary one");
	BOOST_TEST(!selection.contains("c.desc"));
}

BOOST_AUTO_TEST_CASE(AShiftClick_PicksTheRangeFromTheAnchor_InsteadOfTheRest)
{
	edt::asset_selection selection;
	selection.click(0, false, false, k_rows);
	selection.click(5, true, false, k_rows);
	selection.click(3, false, true, k_rows);
	BOOST_TEST((picked(selection) == std::vector<std::string>{ "b.desc", "c.desc", "d.desc" }), "from d.desc, the anchor of the Ctrl click");
	BOOST_TEST(selection.primary() == "b.desc");
	BOOST_TEST(selection.anchor() == "d.desc", "a Shift click keeps the anchor");

	selection.click(1, false, true, k_rows);
	BOOST_TEST((picked(selection) == std::vector<std::string>{ "levels", "a.desc", "b.desc", "c.desc", "d.desc" }));
}

BOOST_AUTO_TEST_CASE(ACtrlShiftClick_AddsTheRange)
{
	edt::asset_selection selection;
	selection.click(0, false, false, k_rows);
	selection.click(4, true, false, k_rows);
	selection.click(5, true, true, k_rows);
	BOOST_TEST((picked(selection) == std::vector<std::string>{ "kit", "c.desc", "d.desc" }));
	BOOST_TEST(selection.primary() == "d.desc");
}

BOOST_AUTO_TEST_CASE(AShiftClickWithoutAnAnchor_PicksThatRow)
{
	edt::asset_selection selection;
	selection.click(3, false, true, k_rows);
	BOOST_TEST((picked(selection) == std::vector<std::string>{ "b.desc" }));
	BOOST_TEST(selection.anchor() == "b.desc");
	selection.click(99, false, false, k_rows);
	BOOST_TEST((picked(selection) == std::vector<std::string>{ "b.desc" }), "a row past the list changes nothing");
}

BOOST_AUTO_TEST_CASE(Retain_DropsWhatIsNoLongerShown_AndClearEmptiesIt)
{
	edt::asset_selection selection;
	selection.click(2, false, false, k_rows);
	selection.click(3, true, false, k_rows);
	selection.click(4, true, false, k_rows);
	selection.retain({ "kit", "a.desc", "b.desc" });
	BOOST_TEST((picked(selection) == std::vector<std::string>{ "a.desc", "b.desc" }));
	BOOST_TEST(selection.primary() == "b.desc", "the primary row went: the last picked one stands");
	BOOST_TEST(selection.anchor().empty());

	selection.clear();
	BOOST_TEST(selection.empty());
	BOOST_TEST(selection.primary().empty());
}

BOOST_AUTO_TEST_CASE(AShiftClickAfterTheAnchorWasDropped_StartsFromTheRowItself)
{
	edt::asset_selection selection;
	selection.click(2, false, false, k_rows);
	selection.retain({ "kit", "levels", "b.desc", "c.desc", "d.desc" });
	BOOST_TEST(selection.anchor().empty());
	const std::vector<std::string> rows{ "kit", "levels", "b.desc", "c.desc", "d.desc" };
	selection.click(3, false, true, rows);
	BOOST_TEST((picked(selection) == std::vector<std::string>{ "c.desc" }));
	BOOST_TEST(selection.anchor() == "c.desc", "the row becomes the anchor");
	selection.click(1, false, true, rows);
	BOOST_TEST((picked(selection) == std::vector<std::string>{ "levels", "b.desc", "c.desc" }));
}

BOOST_AUTO_TEST_CASE(AClickOnNoRows_ChangesNothing)
{
	edt::asset_selection selection;
	selection.click(1, false, false, k_rows);
	selection.click(0, false, false, {});
	selection.click(0, true, true, {});
	BOOST_TEST((picked(selection) == std::vector<std::string>{ "levels" }));
	BOOST_TEST(selection.primary() == "levels");
}

BOOST_AUTO_TEST_CASE(CtrlTakingThePrimaryOff_FallsBackToTheLastPicked)
{
	edt::asset_selection selection;
	selection.click(2, false, false, k_rows);
	selection.click(3, true, false, k_rows);
	selection.click(4, true, false, k_rows);
	BOOST_TEST(selection.primary() == "c.desc");
	selection.click(4, true, false, k_rows);
	BOOST_TEST((picked(selection) == std::vector<std::string>{ "a.desc", "b.desc" }));
	BOOST_TEST(selection.primary() == "b.desc");
}

BOOST_AUTO_TEST_CASE(AShiftClickAfterCtrlPicks_ReplacesThemWithTheRange)
{
	edt::asset_selection selection;
	selection.click(0, false, false, k_rows);
	selection.click(5, true, false, k_rows);
	selection.click(3, false, true, k_rows);
	BOOST_TEST((picked(selection) == std::vector<std::string>{ "b.desc", "c.desc", "d.desc" }), "the anchor is the last Ctrl click");
}

BOOST_AUTO_TEST_CASE(RetainingNoRows_EmptiesEverything)
{
	edt::asset_selection selection;
	selection.click(1, false, false, k_rows);
	selection.click(3, false, true, k_rows);
	selection.retain({});
	BOOST_TEST(selection.empty());
	BOOST_TEST(selection.primary().empty());
	BOOST_TEST(selection.anchor().empty());
}

BOOST_AUTO_TEST_CASE(AFolderThatIsGone_IsShownAsItsNearestParentThatIsThere)
{
	const auto there = [](std::initializer_list<const char*> folders) {
		std::vector<std::filesystem::path> list(folders.begin(), folders.end());
		return [list](const std::filesystem::path& relative) { return std::ranges::find(list, relative) != list.end(); };
	};
	BOOST_TEST(edt::nearest_existing_folder("a/b/c", there({ "a", "a/b", "a/b/c" })) == std::filesystem::path("a/b/c"));
	BOOST_TEST(edt::nearest_existing_folder("a/b/c", there({ "a" })) == std::filesystem::path("a"));
	BOOST_TEST(edt::nearest_existing_folder("a/b/c", there({})).empty(), "res:// itself is always there");
	BOOST_TEST(edt::nearest_existing_folder("", there({})).empty());
}

BOOST_AUTO_TEST_SUITE_END()
