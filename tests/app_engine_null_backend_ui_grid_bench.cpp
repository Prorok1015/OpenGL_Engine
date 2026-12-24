#include <boost/json.hpp>
#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include <snk/common/logger/engine_log.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_model.h>
#include <snk/scene/ui/scn_ui_grid.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <fstream>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

// The frame of a UI world with a grid of 1000 cards, 60 of them whole in view, a card of 4 nodes (#1637, UI_SURFACES 8): the
// scene update and the extract stage on the null backend, at rest, scrolled by a row a frame, jumped to another place every
// frame, and shown from nothing (the elements spawned in one frame). The game's own filling of the elements is timed apart and
// taken out. An optimized build fails when a median is over its limit in each of k_attempts runs (GUI04 of stage A). The JSON is
// named by SNK_BENCH_JSON (default bench_ui_grid.json).

namespace {

namespace tt = boost::unit_test;
namespace json = boost::json;
using bench_clock = std::chrono::steady_clock;

constexpr int k_cards = 1000;
constexpr std::size_t k_elements = 90;
constexpr int k_warm_up_frames = 30;
constexpr int k_measured_frames = 300;
constexpr int k_spawns = 30;
// About 4 times the medians of the first night (run 51283416200: 0.071, 0.076, 0.084 and 0.623 ms), far below the target of
// 1 ms a frame. A runner that is slow for a while does not stay so for all the attempts; a slower grid does.
constexpr double k_limit_ms = 0.3;
constexpr double k_spawn_limit_ms = 2.4;
constexpr int k_attempts = 3;

constexpr const char* k_level = "memory://ui_grid_bench/level.desc";
constexpr const char* k_card = "memory://ui_grid_bench/card.prefab.desc";

constexpr std::string_view k_card_text = R"({"__type":"prefab_desc","__version":5,
	"components":{"frame":{"__type":"ui_image_desc","border":[4,4,4,4],"uv_border":[0.1,0.1,0.1,0.1]}},
	"children":[
		{"__id":"00000000000000d1","name":"art","components":{"a":{"__type":"ui_anchor_desc","max":[1,1],"offset_min":[4,4],"offset_max":[-4,-24]},
			"i":{"__type":"ui_image_desc"}}},
		{"__id":"00000000000000d2","name":"title","components":{"a":{"__type":"ui_anchor_desc","min":[0,1],"max":[1,1],"offset_min":[4,-20],"offset_max":[-4,-4]},
			"i":{"__type":"ui_image_desc"}}},
		{"__id":"00000000000000d3","name":"badge","components":{"a":{"__type":"ui_anchor_desc","min":[1,0],"max":[1,0],"offset_min":[-20,4],"offset_max":[-4,20]},
			"i":{"__type":"ui_image_desc"}}}]})";

std::string level_text()
{
	return std::format(R"({{"__type":"level_desc","__version":2,"name":"ui_grid_bench","worlds":[
		{{"__type":"world_desc","__version":5,"name":"ui","systems":["scn::ui_grid","scn::ui_layout","scn::depth_system","scn::transform_system"],
			"children":[
			{{"name":"cam","components":{{"camera":{{"__type":"camera_desc","__version":2}}}}}},
			{{"name":"layout","components":{{"root":{{"__type":"ui_root_desc","size":[1000,600]}}}},"children":[
				{{"name":"cards","components":{{"a":{{"__type":"ui_anchor_desc","max":[1,1]}},"clip":{{"__type":"ui_clip_desc"}},
					"grid":{{"__type":"ui_grid_desc","item_prefab":"{}","item_size":[90,90],"spacing":[10,10],"count":{},"columns":0}}}}}}]}}]}}]}})",
		k_card, k_cards);
}

void serve_level(res::resource_system& rs)
{
	BOOST_REQUIRE(rs.store_sync(res::tag{ k_card }, test_util::to_bytes(k_card_text)));
	BOOST_REQUIRE(rs.store_sync(res::tag{ k_level }, test_util::to_bytes(level_text())));
}

std::string env_value(const char* name)
{
#ifdef _MSC_VER
	char* buffer = nullptr;
	std::size_t length = 0;
	if (_dupenv_s(&buffer, &length, name) != 0 || buffer == nullptr) return {};
	std::string value(buffer);
	std::free(buffer);
	return value;
#else
	const char* value = std::getenv(name);
	return value ? std::string(value) : std::string();
#endif
}

double milliseconds(bench_clock::duration took)
{
	return std::chrono::duration<double, std::milli>(took).count();
}

double percentile(std::vector<double> values, double part)
{
	if (values.empty()) return 0.0;
	std::ranges::sort(values);
	const auto rank = static_cast<std::size_t>(std::ceil(part * static_cast<double>(values.size())));
	return values[std::clamp<std::size_t>(rank, 1, values.size()) - 1];
}

// The game's part: a card's picture by its index.
struct card_filler
{
	bench_clock::duration took{};
	std::size_t filled = 0;

	void on_item(entt::registry& reg, entt::entity e)
	{
		const auto start = bench_clock::now();
		const float part = static_cast<float>(reg.get<scn::ui_item>(e).index) / static_cast<float>(k_cards);
		for (const entt::entity kid : reg.get<scn::children_component>(e).children) {
			if (auto* image = reg.try_get<scn::ui_image>(kid)) image->color = { part, 1.f - part, 0.5f, 1.f };
		}
		++filled;
		took += bench_clock::now() - start;
	}
};

struct grid_times
{
	std::vector<double> update;
	std::vector<double> extract;
	std::vector<double> total;
	std::vector<double> fill;
	std::size_t filled = 0;
};

struct grid_bench_fixture : test_util::null_engine_fixture
{
	grid_bench_fixture() : null_engine_fixture(false, serve_level)
	{
		auto& levels = storage.require<scn::context_manager>();
		BOOST_REQUIRE(levels.load_level(res::tag{ k_level }));
		levels.level_set().set_mode(ecs::run_mode::play);
		auto& reg = registry();
		reg.get<scn::camera_component>(reg.view<scn::camera_component>().front()).m_viewport.size = { 1000, 600 };
		reg.on_construct<scn::ui_item>().connect<&card_filler::on_item>(filler);
		reg.on_update<scn::ui_item>().connect<&card_filler::on_item>(filler);
		test_util::pump(tasks);
		BOOST_REQUIRE_EQUAL(run_frames(5), 5);
		BOOST_REQUIRE_EQUAL(registry().view<scn::ui_item>().size(), k_elements);
	}

	entt::registry& registry() { return storage.require<scn::context_manager>().level_set().get("ui").state(); }
	scn::ui_scroll& scroll() { return registry().get<scn::ui_scroll>(registry().view<scn::ui_scroll>().front()); }
	scn::ui_grid& grid() { return registry().get<scn::ui_grid>(registry().view<scn::ui_grid>().front()); }

	// `prepare` runs before each frame's update with the number of the frame; a frame is kept when `measured` says so.
	grid_times run(int frames, const std::function<void(int)>& prepare, const std::function<bool(int)>& measured)
	{
		grid_times out;
		int frame = 0;
		bench_clock::time_point start;
		double update_ms = 0.0;
		double fill_ms = 0.0;
		auto& stages = storage.require<app::frame_stage_registry>();
		stages.add_stage("ui_grid_bench_prepare", app::builtin_stage::update, app::stage_side::before, [&](app::stage_context&) {
			prepare(frame);
			filler.took = {};
			filler.filled = 0;
			start = bench_clock::now();
		});
		stages.add_stage("ui_grid_bench_updated", app::builtin_stage::update, app::stage_side::after, [&](app::stage_context&) {
			fill_ms = milliseconds(filler.took);
			update_ms = milliseconds(bench_clock::now() - start) - fill_ms;
		});
		stages.add_stage("ui_grid_bench_extract", app::builtin_stage::extract, app::stage_side::before,
			[&](app::stage_context&) { start = bench_clock::now(); });
		stages.add_stage("ui_grid_bench_extracted", app::builtin_stage::extract, app::stage_side::after, [&](app::stage_context&) {
			const double extract_ms = milliseconds(bench_clock::now() - start);
			if (measured(frame)) {
				out.update.push_back(update_ms);
				out.extract.push_back(extract_ms);
				out.total.push_back(update_ms + extract_ms);
				out.fill.push_back(fill_ms);
				out.filled += filler.filled;
			}
			++frame;
		});
		BOOST_TEST(run_frames(frames) == frames);
		for (const char* name : { "ui_grid_bench_prepare", "ui_grid_bench_updated", "ui_grid_bench_extract", "ui_grid_bench_extracted" }) {
			stages.remove_stage(name);
		}
		return out;
	}

	card_filler filler;
};

struct grid_report
{
	grid_times rest;
	grid_times scroll;
	grid_times jump;
	grid_times spawn;
	std::size_t elements = 0;
};

grid_report measure(int warm_up, int measured_frames, int spawns)
{
	grid_bench_fixture bench;
	const auto after_warm_up = [warm_up](int frame) { return frame >= warm_up; };
	grid_report out;
	out.rest = bench.run(warm_up + measured_frames, [](int) {}, after_warm_up);
	// Down and up again between the ends.
	out.scroll = bench.run(warm_up + measured_frames, [&](int frame) {
		constexpr int rows = 90;
		const int step = frame % (2 * rows);
		bench.scroll().offset = 100.f * static_cast<float>(step < rows ? step : 2 * rows - step);
	}, after_warm_up);
	// A stride that shares no factor with the rows visits them in no order.
	out.jump = bench.run(warm_up + measured_frames, [&](int frame) { bench.scroll().offset = 100.f * static_cast<float>((frame * 37) % 94); }, after_warm_up);
	out.elements = bench.registry().view<scn::ui_item>().size();
	out.spawn = bench.run(2 * spawns, [&](int frame) { bench.grid().count = frame % 2 == 0 ? 0 : k_cards; }, [](int frame) { return frame % 2 == 1; });
	return out;
}

struct limited
{
	std::string_view name;
	const grid_times& times;
	double limit;
	double median() const { return percentile(times.total, 0.5); }
	bool over() const { return median() > limit; }
};

std::vector<limited> limits_of(const grid_report& report)
{
	return { { "at rest", report.rest, k_limit_ms }, { "a row a frame", report.scroll, k_limit_ms }, { "a jump a frame", report.jump, k_limit_ms },
		{ "first shown", report.spawn, k_spawn_limit_ms } };
}

json::object json_of(const grid_times& times)
{
	const std::size_t frames = std::max<std::size_t>(times.total.size(), 1);
	return json::object{
		{ "frames", times.total.size() },
		{ "total_ms_p50", percentile(times.total, 0.5) },
		{ "total_ms_p95", percentile(times.total, 0.95) },
		{ "total_ms_max", percentile(times.total, 1.0) },
		{ "update_ms_p50", percentile(times.update, 0.5) },
		{ "extract_ms_p50", percentile(times.extract, 0.5) },
		{ "fill_ms_p50", percentile(times.fill, 0.5) },
		{ "filled_per_frame", static_cast<double>(times.filled) / static_cast<double>(frames) },
	};
}

}

BOOST_AUTO_TEST_SUITE(UiGridBench)

// In every run, a few frames: the scene of the benchmark does what it says.
BOOST_AUTO_TEST_CASE(TheSceneOfTheBenchmark)
{
	const grid_report report = measure(2, 4, 2);
	BOOST_TEST(report.elements == k_elements);
	BOOST_TEST(report.rest.filled == 0u);
	BOOST_TEST(report.scroll.filled > 0u);
	BOOST_TEST(report.jump.filled > report.scroll.filled);
	BOOST_TEST(report.spawn.filled == 2u * k_elements);
}

// Disabled like the other benchmarks: run by name in an optimized build.
BOOST_AUTO_TEST_CASE(AThousandCards, * tt::disabled())
{
	grid_report report;
	int attempts = 0;
	do {
		report = measure(k_warm_up_frames, k_measured_frames, k_spawns);
		++attempts;
		for (const limited& part : limits_of(report)) {
			egLOG_INFO("bench", "ui grid, {}: update + extract ms p50 {:.4f}, p95 {:.4f}, max {:.4f} (limit of p50 {})", part.name, part.median(),
				percentile(part.times.total, 0.95), percentile(part.times.total, 1.0), part.limit);
		}
	} while (attempts < k_attempts && std::ranges::any_of(limits_of(report), &limited::over));
	BOOST_TEST(report.elements == k_elements);

	const std::string path_env = env_value("SNK_BENCH_JSON");
	const std::string path = path_env.empty() ? std::string{ "bench_ui_grid.json" } : path_env;
	std::ofstream out(path, std::ios::binary | std::ios::trunc);
	out << json::serialize(json::object{
		{ "benchmark", "ui_grid" },
#ifdef NDEBUG
		{ "build", "optimized" },
#else
		{ "build", "unoptimized" },
#endif
		{ "cards", k_cards },
		{ "elements", report.elements },
		{ "attempts", attempts },
		{ "limit_ms", k_limit_ms },
		{ "spawn_limit_ms", k_spawn_limit_ms },
		{ "rest", json_of(report.rest) },
		{ "scroll", json_of(report.scroll) },
		{ "jump", json_of(report.jump) },
		{ "spawn", json_of(report.spawn) },
	}) << '\n';
	BOOST_TEST(out.good());
	egLOG_INFO("bench", "report written to {}", path);
#ifdef NDEBUG
	for (const limited& part : limits_of(report)) {
		BOOST_TEST(!part.over(), part.name << ": the median of " << part.median() << " ms is over " << part.limit << " in " << attempts << " runs");
	}
#endif
}

BOOST_AUTO_TEST_SUITE_END()
