#include <boost/test/unit_test.hpp>
#include "rnd_pipeline_call_fixture.hpp"
#include "rnd_gpu_profiler.h"
#include "rnd_pass_times.h"
#include <snk/common/eng_frame_metrics.h>
#include <snk/common/eng_profiler.h>
#include <algorithm>
#include <chrono>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// The GPU time of the pipelines' passes and the draws (#1815) on the recording driver: a millisecond passes between two of
// its timestamps, and the clock of the metrics moves 100 ms a frame.

namespace
{
	using namespace std::chrono_literals;

	std::unique_ptr<test_util::call_recording_driver> timed_driver()
	{
		test_util::call_recording_driver* made = nullptr;
		test_util::call_recording_swapchain swapchain(&made);
		auto driver = swapchain.create_driver();
		made->set_timer_queries(true);
		return std::unique_ptr<test_util::call_recording_driver>(static_cast<test_util::call_recording_driver*>(driver.release()));
	}

	float gpu_time_of(std::string_view name)
	{
		float time = 0.f;
		for (const ds::profile_entry& entry : ds::profiler_get_thread_data().entries) {
			if (entry.timeline == ds::profiler_timeline::gpu && entry.name && entry.name == name) time = entry.duration_us;
		}
		return time;
	}

	struct metrics_scene_fixture : test_util::pipeline_call_fixture
	{
		metrics_scene_fixture()
		{
			metrics = &storage.construct<ds::frame_metrics>([this] { return now; });
			storage.require<rnd::render_system>().set_metrics(metrics);
			storage.require<app::frame_stage_registry>().add_stage("test_clock", app::builtin_stage::input, app::stage_side::after,
				[this](app::stage_context&) { now += 100ms; });
			auto& world = add_world("main");
			add_camera(world, 0, { 0, 0, 64, 64 });
			add_mesh(world, "box", res::tag::make("shapes/box.geom.desc"), 24, 36,
				make_material("opaque", scn::pass_queue::OPAQUE, "shaders/scene.shader.desc"));
			test_util::pump(tasks);
		}

		std::chrono::steady_clock::time_point now{ 1h };
		ds::frame_metrics* metrics = nullptr;
	};
}

BOOST_AUTO_TEST_SUITE(PassTimesTests)

BOOST_AUTO_TEST_CASE(EveryPassOfTheFrame_IsTimedByItsName_HoweverMany)
{
	const auto driver = timed_driver();
	std::chrono::steady_clock::time_point now{ 1h };
	ds::frame_metrics metrics{ [&now] { return now; } };
	rnd::pass_times times(*driver);
	constexpr int passes = 40;
	metrics.watch();
	for (int frame = 0; frame < 6; ++frame) {
		metrics.begin_frame();
		times.begin_frame(&metrics);
		for (int i = 0; i < passes; ++i) {
			const rnd::pass_times::scope timed(&times, "pipeline", std::format("pass{}", i));
		}
		now += 100ms;
	}
	const ds::metrics_window* window = metrics.window();
	BOOST_REQUIRE(window);
	BOOST_TEST((window->gpu == ds::gpu_metrics::ready));
	BOOST_REQUIRE_EQUAL(window->gpu_passes.size(), static_cast<std::size_t>(passes));
	for (const ds::metric_row& pass : window->gpu_passes) {
		BOOST_TEST(pass.ms == 1.f, boost::test_tools::tolerance(0.001f));
		BOOST_TEST(pass.calls == 1.f, boost::test_tools::tolerance(0.001f));
	}
	BOOST_TEST(window->gpu_passes[3].name == "pipeline / pass3");
	// The queries of a frame are used again.
	BOOST_TEST(driver->timer_queries_made() == rnd::pass_times::k_latency * passes * 2);
}

BOOST_AUTO_TEST_CASE(ADriverWithoutTimerQueries_SaysSo)
{
	const auto driver = timed_driver();
	driver->set_timer_queries(false);
	std::chrono::steady_clock::time_point now{ 1h };
	ds::frame_metrics metrics{ [&now] { return now; } };
	rnd::pass_times times(*driver);
	metrics.watch();
	for (int frame = 0; frame < 6; ++frame) {
		metrics.begin_frame();
		times.begin_frame(&metrics);
		const rnd::pass_times::scope timed(&times, "pipeline", "pass");
		now += 100ms;
	}
	BOOST_REQUIRE(metrics.window());
	BOOST_TEST((metrics.window()->gpu == ds::gpu_metrics::unsupported));
	BOOST_TEST(metrics.window()->gpu_passes.empty());
	BOOST_TEST(driver->timestamps_taken() == 0u);
}

BOOST_AUTO_TEST_CASE(AZoneThatTheFullProfilerDropped_DoesNotEndTheZoneAroundIt)
{
	// #1770
	const auto driver = timed_driver();
	rnd::gpu_profiler profiler;
	profiler.init(*driver);
	for (std::uint32_t frame = 0; frame <= rnd::gpu_profiler::FRAME_LATENCY; ++frame) {
		profiler.begin_frame(frame);
		if (frame == 0) {
			profiler.begin_zone("around");
			for (std::uint32_t i = 0; i < rnd::gpu_profiler::MAX_ZONES_PER_FRAME + 3; ++i) {
				profiler.begin_zone("inner");
				profiler.end_zone();
			}
			profiler.end_zone();
		}
		profiler.end_frame();
	}
	// Inside it lie the two timestamps of every zone that was taken, one begin of the four others and their four ends.
	constexpr float taken = rnd::gpu_profiler::MAX_ZONES_PER_FRAME - 1;
	BOOST_TEST(gpu_time_of("[GPU] around") == (taken * 2 + 5 + 1) * 1000.f, boost::test_tools::tolerance(0.001f));
	BOOST_TEST(gpu_time_of("[GPU] 4 more") == 4'000.f, boost::test_tools::tolerance(0.001f));
	profiler.shutdown();
}

BOOST_AUTO_TEST_CASE(TheTimesOfAFrame_AreNotThoseOfTheFramesDrawnWhileItWaited)
{
	// #2314
	const auto driver = timed_driver();
	rnd::gpu_profiler profiler;
	profiler.init(*driver);
	for (std::uint32_t frame = 0; frame <= rnd::gpu_profiler::FRAME_LATENCY; ++frame) {
		profiler.begin_frame(frame);
		profiler.begin_zone("of a waiting frame");
		if (frame == 0) {
			profiler.begin_zone("inside");
			profiler.end_zone();
		}
		profiler.end_zone();
		profiler.end_frame();
	}
	BOOST_TEST(gpu_time_of("[GPU] of a waiting frame") == 3'000.f, boost::test_tools::tolerance(0.001f));
	profiler.shutdown();
}

BOOST_FIXTURE_TEST_CASE(AFrameNobodyWatches_MakesNoQuery, metrics_scene_fixture)
{
	call_recorder().set_timer_queries(true);
	BOOST_REQUIRE_EQUAL(run_frames(8), 8);
	BOOST_TEST(call_recorder().timer_queries_made() == 0u);
	BOOST_TEST(call_recorder().timestamps_taken() == 0u);
	BOOST_TEST((metrics->window() == nullptr));
}

BOOST_FIXTURE_TEST_CASE(AWatchedFrame_GivesThePassesTheStagesAndTheDraws_AndStopsAfterTheLastWatch, metrics_scene_fixture)
{
	call_recorder().set_timer_queries(true);
	BOOST_REQUIRE_EQUAL(run_frames(8), 8);
	// As an agent that asks once a second.
	for (int second = 0; second < 3; ++second) {
		metrics->watch();
		BOOST_REQUIRE_EQUAL(run_frames(10), 10);
	}
	const ds::metrics_window* window = metrics->window();
	BOOST_REQUIRE(window);
	BOOST_TEST((window->gpu == ds::gpu_metrics::ready));
	const auto has = [](const std::vector<ds::metric_row>& rows, std::string_view end) {
		return std::ranges::any_of(rows, [end](const ds::metric_row& row) { return row.name.ends_with(end); });
	};
	BOOST_TEST(has(window->gpu_passes, "default.pipeline.desc / opaque_screen"));
	BOOST_TEST(has(window->gpu_passes, "default.pipeline.desc / transparent"));
	BOOST_TEST(has(window->stages, "extract"));
	BOOST_TEST(has(window->stages, "render"));
	BOOST_TEST(window->draws >= 1.f);
	BOOST_TEST(window->triangles >= 12.f);

	BOOST_REQUIRE_EQUAL(run_frames(45), 45);
	BOOST_TEST(!metrics->watched());
	const std::size_t taken = call_recorder().timestamps_taken();
	BOOST_TEST(taken > 0u);
	BOOST_REQUIRE_EQUAL(run_frames(10), 10);
	BOOST_TEST(call_recorder().timestamps_taken() == taken);
}

BOOST_AUTO_TEST_SUITE_END()
