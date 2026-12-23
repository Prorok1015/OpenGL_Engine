#include <boost/test/unit_test.hpp>
#include "edt_project_upgrade.h"
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace {

struct upgrade_fixture
{
	upgrade_fixture()
		: upgrade(ports())
	{
	}

	edt::project_upgrade::ports ports()
	{
		edt::project_upgrade::ports out;
		out.can_build = [this] { return has_code; };
		out.build = [this](std::function<void(const edt::build_outcome&)> done) {
			steps.emplace_back("build");
			built = std::move(done);
		};
		out.reload = [this](const std::string& module, std::function<void(const core::reload_report&)> done) {
			steps.push_back("reload " + module);
			done(core::reload_report{ module == broken ? core::reload_status::refused : core::reload_status::reloaded,
				module == broken ? "no entry" : "" });
		};
		out.open_migration = [this] { steps.emplace_back("migration"); };
		out.stopped = [this](const std::string& why) { reasons.push_back(why); };
		return out;
	}

	static edt::build_outcome succeeded()
	{
		edt::build_outcome out;
		out.kind = edt::build_outcome::succeeded;
		out.modules.resize(2);
		out.modules[0].module = "game";
		out.modules[1].module = "game_editor";
		return out;
	}

	bool has_code = true;
	std::string broken;
	std::vector<std::string> steps;
	std::vector<std::string> reasons;
	std::function<void(const edt::build_outcome&)> built;
	edt::project_upgrade upgrade;
};

}

BOOST_FIXTURE_TEST_SUITE(EdtProjectUpgradeTests, upgrade_fixture)

BOOST_AUTO_TEST_CASE(BuildsThenReloadsThenOpensTheMigration)
{
	upgrade.start();
	BOOST_TEST((steps == std::vector<std::string>{ "build" }));
	built(succeeded());
	BOOST_TEST((steps == std::vector<std::string>{ "build", "reload game", "reload game_editor", "migration" }));
	BOOST_TEST(reasons.empty());
}

BOOST_AUTO_TEST_CASE(AProjectWithoutCodeGoesStraightToTheMigration)
{
	has_code = false;
	upgrade.start();
	BOOST_TEST((steps == std::vector<std::string>{ "migration" }));
}

BOOST_AUTO_TEST_CASE(AFailedBuildStopsBeforeTheMigration)
{
	upgrade.start();
	edt::build_outcome failed;
	failed.message = "1 error";
	built(failed);
	BOOST_TEST((steps == std::vector<std::string>{ "build" }));
	BOOST_TEST((reasons == std::vector<std::string>{ "1 error" }));
}

BOOST_AUTO_TEST_CASE(AModuleThatDoesNotLoadStopsBeforeTheMigration)
{
	broken = "game";
	upgrade.start();
	built(succeeded());
	BOOST_TEST((steps == std::vector<std::string>{ "build", "reload game" }));
	BOOST_REQUIRE_EQUAL(reasons.size(), 1u);
	BOOST_TEST(reasons[0].find("no entry") != std::string::npos);
}

BOOST_AUTO_TEST_SUITE_END()
