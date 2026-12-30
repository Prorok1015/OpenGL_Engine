#include <boost/test/unit_test.hpp>
#include "edt_game_package_component.h"
#include <snk/editor/edt_dialog_service.h>
#include <boost/json/parse.hpp>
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
		ports.precheck = [this](const fs::path&) -> std::variant<std::shared_ptr<void>, std::string> {
			if (!refusal.empty()) return refusal;
			return std::shared_ptr<void>{};
		};
		ports.sources = [] { return std::string("sources"); };
		ports.build_module = [this](std::stop_token, std::vector<edt::problem>& problems) {
			++module_builds;
			problems = compiler_rows;
			return module_error;
		};
		ports.busy_reason = [this] { return busy; };
		ports.started = [this] { ++starts; };
		// The test's thread is both: the job's work runs on it.
		ports.post_main = [](std::function<void()> fn) { fn(); };
		ports.save_all = [this] {
			++saves;
			unsaved.reset();
		};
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
	std::string refusal;
	std::string module_error;
	std::vector<edt::problem> compiler_rows;
	std::optional<std::string> busy;
	int starts = 0;
	int module_builds = 0;
	int saves = 0;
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
	refusal = "the game is running";
	BOOST_TEST(agent().code == "refused");
	BOOST_TEST(module_builds == 0);
}

BOOST_AUTO_TEST_CASE(OneJobBuildsTheModuleAndPackages_AndTheAnswerNamesIt)
{
	const edt::action_result started = agent({ { "output", "dist" } });
	BOOST_REQUIRE_MESSAGE(started.ok, started.error);
	BOOST_TEST(started.value.as_object().at("job").to_number<std::uint64_t>() == component->job());
	BOOST_TEST(component->job() != 0u);
	BOOST_TEST(component->blocker().has_value());
	BOOST_TEST(agent().code == "busy");

	run_to_end();
	BOOST_TEST(module_builds == 1);
	BOOST_TEST((prepared_output == root / "dist"));
	BOOST_TEST(!component->running());
	BOOST_TEST(rows().empty());
}

BOOST_AUTO_TEST_CASE(AFailedModuleOrPackageIsARowInProblems)
{
	module_error = "1 error";
	BOOST_REQUIRE(agent().ok);
	run_to_end();
	BOOST_REQUIRE_EQUAL(rows().size(), 1u);
	BOOST_TEST(rows()[0].message.find("1 error") != std::string::npos);

	// The cook's errors lead to their files, not to one row that says it failed.
	module_error.clear();
	outcome.code = edt::k_package_data;
	outcome.report.emplace();
	outcome.report->problems.push_back({ gck::severity::error, gck::problem_kind::missing_reference, "res://a.desc", "/mesh",
		"no file", { "res://main.desc", "res://a.desc" } });
	BOOST_REQUIRE(agent().ok);
	run_to_end();
	BOOST_REQUIRE_EQUAL(rows().size(), 1u);
	BOOST_TEST(rows()[0].file == "res://a.desc");
	BOOST_TEST(rows()[0].message == "/mesh: no file");
	BOOST_TEST(edt::package_pointer(rows()[0]) == "/mesh");
	BOOST_TEST((rows()[0].notes == std::vector<std::string>{ "res://main.desc -> res://a.desc" }));
}

BOOST_AUTO_TEST_CASE(ABuildOrAReloadThatMustWaitRefusesBeforeAnythingIsBuilt)
{
	busy = "a game build is running";
	const edt::action_result refused = agent();
	BOOST_TEST(refused.code == "busy");
	BOOST_TEST(refused.error == "a game build is running");
	BOOST_TEST(module_builds == 0);
	BOOST_TEST(starts == 0);
}

BOOST_AUTO_TEST_CASE(CompilerErrorsAreRowsWithTheirFileAndLine)
{
	edt::problem row;
	row.file = "C:/game/code/src/game_module.cpp";
	row.line = 12;
	row.message = "expected ';'";
	compiler_rows = { row };
	module_error = "the preset 'debuggame' did not build";
	BOOST_REQUIRE(agent().ok);
	run_to_end();
	BOOST_TEST(starts == 1);
	BOOST_REQUIRE_EQUAL(rows().size(), 1u);
	BOOST_TEST(rows()[0].file == row.file);
	BOOST_TEST(rows()[0].line == 12);
}

BOOST_AUTO_TEST_CASE(APointerLeadsThroughWorldsAndChildrenToTheNode)
{
	const boost::json::value level = boost::json::parse(
		R"({"worlds":[{},{"children":[{"__id":"a1","children":[{},{"__id":"ff"}]}]}]})");
	const edt::package_node node = edt::package_node_of(level, "/worlds/1/children/0/children/1/components/mesh");
	BOOST_CHECK(node.world == std::optional<std::size_t>{ 1 });
	BOOST_TEST((node.path == std::vector<std::uint64_t>{ 0xa1, 0xff }));
	BOOST_TEST(edt::package_node_of(level, "/worlds/9/children/0").path.empty());
	BOOST_TEST(edt::package_node_of(level, "/name").path.empty());

	const edt::package_node field = edt::package_node_of(level, "/worlds/1/children/0/children/1/components/a~1b/material/0");
	BOOST_TEST(field.node_id == 0xffu);
	BOOST_TEST(field.component == "a/b");
	BOOST_TEST(field.field == "/material/0");
	const edt::package_node of_root = edt::package_node_of(boost::json::parse(R"({"__id":"b2"})"), "/components/mesh/material");
	BOOST_TEST(of_root.path.empty());
	BOOST_TEST(of_root.node_id == 0xb2u);
	BOOST_TEST(of_root.component == "mesh");
	BOOST_TEST(edt::package_node_of(level, "/name").component.empty());
}

BOOST_AUTO_TEST_SUITE_END()
