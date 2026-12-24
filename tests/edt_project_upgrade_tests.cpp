#include <boost/test/unit_test.hpp>
#include "edt_project_upgrade.h"
#include "test_fixture_project.hpp"
#include "test_scene_env.hpp"
#include <snk/project/prj_project.h>
#include <snk/project_migration/pmg_asset_steps.h>
#include <snk/project_migration/pmg_command.h>
#include <snk/resource/resolvers/res_vfs_resolver.h>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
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
		out.declined = [this] { return declined; };
		out.unloaded = [this] { return unloaded; };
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
	bool declined = false;
	std::vector<std::string> unloaded;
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

BOOST_AUTO_TEST_CASE(AModuleThatIsNotLoadedKeepsTheMigrationClosed)
{
	unloaded = { "game" };
	has_code = false;
	upgrade.start();
	BOOST_TEST((steps.empty()));

	// The build went through and left no file of the module.
	has_code = true;
	upgrade.start();
	edt::build_outcome none;
	none.kind = edt::build_outcome::succeeded;
	built(none);
	BOOST_TEST((steps == std::vector<std::string>{ "build" }));
	BOOST_REQUIRE_EQUAL(reasons.size(), 2u);
	BOOST_TEST(reasons[1].find("game") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(ADeclinedProjectIsNotBuiltNorAskedAbout)
{
	declined = true;
	upgrade.start();
	BOOST_TEST(steps.empty());
	BOOST_TEST(reasons.size() == 1u);
}

BOOST_AUTO_TEST_CASE(AFailureTheBuilderAlreadyShowedIsNotToldTwice)
{
	upgrade.start();
	edt::build_outcome failed;
	failed.told = true;
	built(failed);
	BOOST_TEST(reasons.empty());
	BOOST_TEST((steps == std::vector<std::string>{ "build" }));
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

namespace {

namespace fs = std::filesystem;
namespace pmg = prj::migration;

std::string read_text(const fs::path& path)
{
	std::ifstream in(path, std::ios::binary);
	return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

std::map<std::string, std::string> snapshot(const fs::path& root)
{
	std::map<std::string, std::string> files;
	for (const auto& entry : fs::recursive_directory_iterator(root)) {
		if (entry.is_regular_file()) files[fs::relative(entry.path(), root).generic_string()] = read_text(entry.path());
	}
	return files;
}

// The flow over a copy of the project of old versions, its last step the real migration.
struct old_project_fixture : upgrade_fixture, test_util::scene_env
{
	old_project_fixture()
	{
		pmg::register_project_steps(steps_of_project);
		rs->unregistrate_resolver(res::tag::default_protocol());
		rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ copy.res() });
		// What a person fixes before a migration goes through whole.
		for (const char* name : { "broken.desc", "newer.desc", "module/unknown.desc" }) fs::remove(copy.res() / name);
	}

	edt::project_upgrade::ports migrating_ports()
	{
		edt::project_upgrade::ports out = ports();
		out.open_migration = [this] {
			pmg::command_context context{ copy.root(), *descs, *rs, &steps_of_project, {},
				[] { return std::string{ "upgrade" }; }, {}, {}, {} };
			context.print = [](std::string_view) {};
			code = pmg::run_migrate({}, context);
		};
		return out;
	}

	test_util::fixture_copy copy{ "migration_v1" };
	pmg::project_step_registry steps_of_project;
	int code = -1;
};

}

BOOST_FIXTURE_TEST_SUITE(EdtProjectUpgradeOfAnOldProjectTests, old_project_fixture)

BOOST_AUTO_TEST_CASE(AFailedStepChangesNothing_AndTheWholeFlowMigratesWithABackup)
{
	edt::project_upgrade flow(migrating_ports());
	const auto before = snapshot(copy.root());

	flow.start();
	built(edt::build_outcome{});
	BOOST_TEST((snapshot(copy.root()) == before));

	broken = "game";
	flow.start();
	built(succeeded());
	BOOST_TEST((snapshot(copy.root()) == before));
	BOOST_TEST(code == -1);

	broken.clear();
	flow.start();
	built(succeeded());
	BOOST_TEST(code == pmg::k_exit_done);
	const std::string manifest = read_text(copy.root() / "project.snkproj");
	BOOST_TEST(manifest.find(prj::to_string(prj::current_engine_version())) != std::string::npos);
	const fs::path migration = copy.root() / ".snk/migrations/upgrade";
	BOOST_TEST(fs::is_directory(migration / "backup"));
	BOOST_TEST(fs::is_regular_file(migration / "report.json"));
}

BOOST_AUTO_TEST_SUITE_END()
