#include <boost/test/unit_test.hpp>
#include "edt_help_pages.h"
#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

// Help > Documentation and "Help" of a window's tab (#2300): which page of the installed guide is opened.

namespace {

struct installed_guide
{
	std::set<std::string, std::less<>> pages{ "index.html", "editor/windows.html", "window/git.html" };
	std::string refusal;
	std::vector<std::string> opened;
	std::vector<std::string> reports;

	edt::help_pages make()
	{
		return edt::help_pages({
			.file_of = [this](std::string_view page) {
				return pages.contains(page) ? std::optional{ std::filesystem::path{ page } } : std::nullopt;
			},
			.open = [this](const std::filesystem::path& file) {
				opened.push_back(file.generic_string());
				return refusal;
			},
			.report = [this](const std::string& why) { reports.push_back(why); } });
	}
};

}

BOOST_FIXTURE_TEST_SUITE(EdtHelpPages, installed_guide)

BOOST_AUTO_TEST_CASE(TheContents_AndTheSectionOfAWindow_AreOpened)
{
	const edt::help_pages help = make();
	BOOST_TEST(help.available());
	help.open_contents();
	help.open_window("git");
	BOOST_TEST(opened == (std::vector<std::string>{ "index.html", "window/git.html" }), boost::test_tools::per_element());
	BOOST_TEST(reports.empty());
}

BOOST_AUTO_TEST_CASE(AWindowWithoutASection_OpensTheListOfWindows)
{
	const edt::help_pages help = make();
	for (const char* id : { "of_a_module", "data_document/3", "../git", "" }) help.open_window(id);
	BOOST_TEST(opened == std::vector<std::string>(4, "editor/windows.html"), boost::test_tools::per_element());
}

BOOST_AUTO_TEST_CASE(AnEditorWithoutTheGuide_SaysSo)
{
	pages.clear();
	const edt::help_pages help = make();
	BOOST_TEST(!help.available());
	help.open_contents();
	BOOST_TEST(opened.empty());
	BOOST_REQUIRE_EQUAL(reports.size(), 1u);
	BOOST_TEST(reports[0].find("index.html") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(WhyTheSystemDidNotOpenIt_ReachesThePerson)
{
	refusal = "xdg-open was not found in PATH";
	make().open_contents();
	BOOST_REQUIRE_EQUAL(reports.size(), 1u);
	BOOST_TEST(reports[0].find(refusal) != std::string::npos);
}

BOOST_AUTO_TEST_SUITE_END()
