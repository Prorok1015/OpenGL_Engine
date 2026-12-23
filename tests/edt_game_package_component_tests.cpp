#include <boost/test/unit_test.hpp>
#include "edt_game_package_component.h"
#include <snk/editor/edt_dialog_service.h>
#include <filesystem>
#include <format>
#include <memory>
#include <random>
#include <string>
#include <system_error>
#include <vector>

namespace fs = std::filesystem;

namespace {

struct component_fixture
{
	component_fixture()
	{
		ds::task_system_config config;
		config.mode = ds::policy::manual;
		tasks = std::make_unique<ds::task_system>(config);
		jobs = std::make_unique<edt::job_service>(*tasks);
		dialogs.set_registrar([](std::string_view, std::function<bool()>) {});
		root = fs::temp_directory_path() / std::format("snk_package_component_{:08x}", std::random_device{}());
		fs::create_directories(root);

		edt::game_package_component::ports ports{ .jobs = *jobs, .problems = problems, .dialogs = dialogs, .actions = actions };
		ports.project_root = root;
		ports.disabled_reason = [] { return std::string{}; };
		ports.trusted = [this] { return trusted; };
		ports.unsaved_reason = [this] { return unsaved; };
		ports.busy_reason = [] { return std::optional<std::string>{}; };
		ports.build_module = [this](std::function<void(std::optional<std::string>)> done) { module_built = std::move(done); };
		ports.sources = [] { return std::string("sources"); };
		ports.prepare = [this](const fs::path& output, const std::string& sources)
			-> std::variant<edt::game_package_component::package_work, std::string> {
			prepared_output = output;
			BOOST_TEST(sources == "sources");
			return edt::game_package_component::package_work(
				[result = outcome](std::stop_token, const std::function<void(edt::package_stage)>&) { return result; });
		};
		component = std::make_unique<edt::game_package_component>(std::move(ports));
		outcome.code = edt::k_package_done;
	}

	~component_fixture()
	{
		component.reset();
		jobs->cancel_all_and_wait();
		std::error_code ec;
		fs::remove_all(root, ec);
	}

	edt::action_result agent(boost::json::object args = {})
	{
		return actions.invoke(edt::game_package_component::k_action_id, args, cmd::origin::agent("s1"));
	}

	void run_to_end()
	{
		while (tasks->run_one(ds::lane::io)) {}
		tasks->drain_main();
	}

	std::vector<edt::problem> rows() const
	{
		std::vector<edt::problem> out;
		for (const auto& row : problems.list()) {
			if (row.source == edt::game_package_component::k_problem_source) out.push_back(row.item);
		}
		return out;
	}

	std::unique_ptr<ds::task_system> tasks;
	std::unique_ptr<edt::job_service> jobs;
	edt::problem_list problems;
	edt::dialog_service dialogs;
	edt::action_registry actions;
	fs::path root;
	bool trusted = true;
	std::optional<std::string> unsaved;
	std::function<void(std::optional<std::string>)> module_built;
	fs::path prepared_output;
	edt::package_result outcome;
	std::unique_ptr<edt::game_package_component> component;
};

}

BOOST_FIXTURE_TEST_SUITE(EdtGamePackageComponentTests, component_fixture)

BOOST_AUTO_TEST_CASE(TheCommandIsDeniedByDefaultAsBuildGameIs)
{
	const cmd::command_desc* command = actions.commands().find(edt::game_package_component::k_action_id);
	BOOST_REQUIRE(command != nullptr);
	BOOST_CHECK(command->risk == cmd::danger::deny_by_default);
	BOOST_TEST(command->mutates);
}

BOOST_AUTO_TEST_CASE(AnAgentIsRefusedWithoutTrustWithUnsavedChangesOrOutsideTheProject)
{
	trusted = false;
	BOOST_TEST(agent().code == std::string(cmd::codes::denied));
	trusted = true;
	unsaved = "the level has unsaved changes";
	BOOST_TEST(agent().code == std::string(cmd::codes::needs_input));
	unsaved.reset();
	BOOST_TEST(agent({ { "output", "../outside" } }).code == "invalid_args");
	BOOST_TEST(agent({ { "output", "." } }).code == "invalid_args");
	BOOST_TEST(!module_built);
}

BOOST_AUTO_TEST_CASE(TheModuleIsBuiltBeforeTheJob_AndNothingElseBuildsWhileItRuns)
{
	BOOST_REQUIRE(agent({ { "output", "dist" } }).ok);
	BOOST_TEST(component->running());
	BOOST_TEST(!component->blocker().has_value());
	BOOST_TEST(agent().code == "busy");

	module_built(std::nullopt);
	BOOST_TEST((prepared_output == root / "dist"));
	BOOST_TEST(component->blocker().has_value());
	run_to_end();
	BOOST_TEST(!component->running());
	BOOST_TEST(rows().empty());
}

BOOST_AUTO_TEST_CASE(AFailedModuleOrPackageIsARowInProblems)
{
	BOOST_REQUIRE(agent().ok);
	module_built("1 error");
	BOOST_TEST(!component->running());
	BOOST_REQUIRE_EQUAL(rows().size(), 1u);
	BOOST_TEST(rows()[0].message.find("1 error") != std::string::npos);

	// The cook's errors lead to their files, not to one row that says it failed.
	outcome.code = edt::k_package_data;
	outcome.report.emplace();
	outcome.report->problems.push_back({ gck::severity::error, gck::problem_kind::missing_reference, "res://a.desc", "/mesh",
		"no file", { "res://main.desc", "res://a.desc" } });
	BOOST_REQUIRE(agent().ok);
	module_built(std::nullopt);
	run_to_end();
	BOOST_REQUIRE_EQUAL(rows().size(), 1u);
	BOOST_TEST(rows()[0].file == "res://a.desc");
	BOOST_TEST(rows()[0].message == "/mesh: no file");
	BOOST_TEST((rows()[0].notes == std::vector<std::string>{ "res://main.desc -> res://a.desc" }));
}

BOOST_AUTO_TEST_SUITE_END()
