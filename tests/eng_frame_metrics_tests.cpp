#include <boost/test/unit_test.hpp>
#include "test_manual_tasks.hpp"
#include <snk/application/app_frame_stage.h>
#include <snk/application/app_loop_service.h>
#include <snk/application/app_metrics_command.h>
#include <snk/command/cmd_registry.h>
#include <snk/common/eng_frame_metrics.h>
#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>
#include <chrono>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// ds::frame_metrics and `metrics.get` (#1815) on a clock the test moves by hand.

namespace
{
	using namespace std::chrono_literals;
	namespace json = boost::json;
	using ds::metric_kind;

	struct metrics_fixture
	{
		std::chrono::steady_clock::time_point now{ 1h };
		ds::frame_metrics metrics{ [this] { return now; } };

		// `frames` frames of 100 ms, each with 30 ms of "update".
		void run(int frames)
		{
			for (int i = 0; i < frames; ++i) {
				metrics.begin_frame();
				metrics.add(metric_kind::stage, "update", 30ms);
				now += 100ms;
			}
		}
	};

	const ds::metric_row* row_of(const std::vector<ds::metric_row>& rows, std::string_view name)
	{
		for (const ds::metric_row& row : rows) {
			if (row.name == name) return &row;
		}
		return nullptr;
	}
}

BOOST_FIXTURE_TEST_SUITE(FrameMetricsTests, metrics_fixture)

BOOST_AUTO_TEST_CASE(WithoutAWatcher_NothingIsMeasured)
{
	run(20);
	BOOST_TEST(!metrics.watched());
	BOOST_TEST((metrics.window() == nullptr));
}

BOOST_AUTO_TEST_CASE(AWindow_GivesTheAverageAndTheWorstFrame)
{
	const auto tolerance = boost::test_tools::tolerance(0.001f);
	metrics.watch();
	run(4);
	BOOST_TEST(metrics.watched());
	BOOST_TEST((metrics.window() == nullptr));
	metrics.begin_frame();
	metrics.add(metric_kind::stage, "update", 50ms);
	metrics.add(metric_kind::stage, "update", 30ms);
	metrics.add(metric_kind::system, "move", 5ms);
	metrics.add_wait(10ms);
	metrics.add_draws(20, 300);
	metrics.add_debug_lines(50, 5);
	now += 200ms;
	metrics.begin_frame();

	const ds::metrics_window* window = metrics.window();
	BOOST_REQUIRE(window);
	BOOST_TEST(window->frames == 5u);
	BOOST_TEST(window->frame_ms == 120.f, tolerance);
	BOOST_TEST(window->worst_frame_ms == 200.f, tolerance);
	BOOST_TEST(window->wait_ms == 2.f, tolerance);
	BOOST_TEST(window->draws == 4.f, tolerance);
	BOOST_TEST(window->triangles == 60.f, tolerance);
	BOOST_TEST(window->debug_lines == 10.f, tolerance);
	BOOST_TEST(window->debug_lines_dropped == 1.f, tolerance);
	const ds::metric_row* update = row_of(window->stages, "update");
	BOOST_REQUIRE(update);
	BOOST_TEST(update->ms == 40.f, tolerance);
	BOOST_TEST(update->worst_ms == 80.f, tolerance);
	BOOST_TEST(update->calls == 1.2f, tolerance);
	BOOST_TEST((row_of(window->systems, "move") != nullptr));
	BOOST_TEST((window->gpu == ds::gpu_metrics::measuring));
}

BOOST_AUTO_TEST_CASE(ARowThatStopped_LeavesTheNextWindow)
{
	metrics.watch();
	metrics.begin_frame();
	metrics.add(metric_kind::system, "once", 1ms);
	run(6);
	BOOST_REQUIRE(metrics.window());
	BOOST_TEST((row_of(metrics.window()->systems, "once") != nullptr));
	run(6);
	BOOST_TEST((row_of(metrics.window()->systems, "once") == nullptr));
}

BOOST_AUTO_TEST_CASE(TheMeasuring_StopsFiveSecondsAfterTheLastWatch)
{
	for (int second = 0; second < 8; ++second) {
		metrics.watch();
		run(10);
		BOOST_TEST(metrics.watched());
	}
	run(39);
	BOOST_TEST(metrics.watched());
	run(2);
	BOOST_TEST(!metrics.watched());
	BOOST_TEST((metrics.window() == nullptr));

	metrics.watch();
	run(1);
	BOOST_TEST(metrics.watched());
	BOOST_TEST((metrics.window() == nullptr));
}

BOOST_AUTO_TEST_CASE(TheLoop_TimesItsStagesByNameAndTheFrameLimit)
{
	ds::app_data_storage storage;
	auto& watched = storage.construct<ds::frame_metrics>([this] { return now; });
	app::frame_stage_registry stages;
	stages.set_body(app::builtin_stage::update, [this](app::stage_context&) { now += 60ms; });
	stages.add_stage("extra", app::builtin_stage::update, app::stage_side::after, [&](app::stage_context&) {
		now += 20ms;
		// Gone before its time is added.
		stages.remove_stage("extra");
	});
	app::loop_service loop(stages);
	loop.set_frame_limit(10);
	loop.set_sleep_until([this](std::chrono::steady_clock::time_point) { now += 40ms; });
	loop.init(storage);
	watched.watch();
	for (int i = 0; i < 6; ++i) loop.on_step(storage);

	const ds::metrics_window* window = watched.window();
	BOOST_REQUIRE(window);
	const auto tolerance = boost::test_tools::tolerance(0.001f);
	BOOST_TEST(window->frames == 5u);
	BOOST_TEST(window->wait_ms == 40.f, tolerance);
	const ds::metric_row* update = row_of(window->stages, "update");
	const ds::metric_row* extra = row_of(window->stages, "extra");
	BOOST_REQUIRE(update);
	BOOST_REQUIRE(extra);
	BOOST_TEST(update->ms == 60.f, tolerance);
	BOOST_TEST(extra->worst_ms == 20.f, tolerance);
	BOOST_TEST(extra->calls == 0.2f, tolerance);
}

BOOST_AUTO_TEST_CASE(TheCommand_StartsTheMeasuringAndAnswersTheWindow)
{
	ds::task_system tasks{ test_util::manual_tasks() };
	cmd::command_registry commands;
	const cmd::registration registered = app::register_metrics_command(commands, metrics, tasks, nullptr);
	BOOST_REQUIRE(registered.active());
	BOOST_TEST((commands.find("metrics.get")->category == cmd::agent_category::read));

	const auto get = [&](std::string_view args = "{}") {
		cmd::result result = commands.invoke("metrics.get", json::parse(args), cmd::origin::test());
		BOOST_REQUIRE_MESSAGE(result.ok, result.error);
		return std::move(result.value.as_object());
	};
	const json::object first = get();
	BOOST_TEST(first.at("state").as_string() == "measuring");
	BOOST_TEST(first.at("gpu_state").as_string() == "measuring");
	BOOST_TEST(!first.contains("frame"));
	BOOST_TEST(first.contains("tasks"));

	run(6);
	const json::object ready = get();
	BOOST_TEST(ready.at("state").as_string() == "ready");
	BOOST_TEST(ready.at("frame").at("ms").as_double() == 100.0, boost::test_tools::tolerance(0.001));
	const json::array& stages = ready.at("cpu").at("stages").as_array();
	BOOST_REQUIRE_EQUAL(stages.size(), 1u);
	BOOST_TEST(stages[0].at("name").as_string() == "update");
	BOOST_TEST(!ready.contains("gpu"));

	const json::object one = get(R"({"sections":["draws"]})");
	BOOST_TEST(one.contains("draws"));
	BOOST_TEST(!one.contains("cpu"));
	BOOST_TEST(!one.contains("tasks"));
	BOOST_TEST(!commands.invoke("metrics.get", json::parse(R"({"sections":["nothing"]})"), cmd::origin::test()).ok);
}

BOOST_AUTO_TEST_CASE(TheCommand_CountsTheTasksAndFiltersTheirNames)
{
	ds::task_system tasks{ test_util::manual_tasks() };
	cmd::command_registry commands;
	cmd::log_read_filter filter;
	filter.redact = [](std::string_view, const cmd::origin&) { return std::string("hidden"); };
	const cmd::registration registered = app::register_metrics_command(commands, metrics, tasks, &filter);

	json::object seen;
	const auto running = tasks.run(ds::lane::compute, { .name = "Import /home/me/cat.png", .category = "import" }, [&](ds::task_context&) {
		const ds::lane_load load = tasks.load(ds::lane::compute);
		BOOST_TEST(load.running == 1u);
		BOOST_TEST(load.queued == 1u);
	});
	const auto unseen = tasks.run(ds::lane::compute, { .name = "Thumbnail", .category = "thumbnail", .visible = false }, [](ds::task_context&) {});
	seen = commands.invoke("metrics.get", json::parse(R"({"sections":["tasks"]})"), cmd::origin::test()).value.at("tasks").as_object();
	BOOST_TEST(seen.at("compute").at("queued").to_number<int>() == 2);
	BOOST_TEST(seen.at("io").at("queued").to_number<int>() == 0);
	const json::array& list = seen.at("list").as_array();
	BOOST_REQUIRE_EQUAL(list.size(), 1u);
	BOOST_TEST(list[0].at("name").as_string() == "hidden");

	BOOST_TEST(tasks.run_one(ds::lane::compute));
	BOOST_TEST(tasks.load(ds::lane::compute).queued == 1u);
	BOOST_TEST(tasks.run_one(ds::lane::compute));
	BOOST_TEST(tasks.load(ds::lane::compute).queued == 0u);
}

BOOST_AUTO_TEST_SUITE_END()
