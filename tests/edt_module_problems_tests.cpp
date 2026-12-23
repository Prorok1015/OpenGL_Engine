#include <boost/test/unit_test.hpp>
#include "edt_module_problems.h"
#include <set>
#include <string>

BOOST_AUTO_TEST_SUITE(EdtModuleProblemsTests)

BOOST_AUTO_TEST_CASE(ARefusedModuleHasARowUntilItRunsTheCurrentBuild)
{
	edt::problem_list problems;
	std::set<std::string> current;
	edt::module_problem_publisher rows(problems, [&current](const std::string& module) { return current.contains(module); });

	rows.refused({});
	BOOST_TEST(problems.list().empty());
	rows.refused({ "game", "game_editor" });
	BOOST_REQUIRE_EQUAL(problems.list().size(), 2u);
	BOOST_TEST(problems.list()[0].source == "modules");
	BOOST_TEST(problems.list()[0].item.message.find("'game'") != std::string::npos);

	rows.refresh();
	BOOST_TEST(problems.list().size() == 2u);
	current = { "game" };
	rows.refresh();
	BOOST_REQUIRE_EQUAL(problems.list().size(), 1u);
	BOOST_TEST(problems.list()[0].item.message.find("'game_editor'") != std::string::npos);
	current.insert("game_editor");
	rows.refresh();
	BOOST_TEST(problems.list().empty());
}

BOOST_AUTO_TEST_SUITE_END()
