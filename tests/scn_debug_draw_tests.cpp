#include <boost/test/unit_test.hpp>
#include "heap_allocation_counter.hpp"
#include "rnd_pipeline_call_fixture.hpp"
#include <snk/common/eng_frame_metrics.h>
#include <snk/common/logger/engine_log_sinks.h>
#include <snk/config/cfg_variables.h>
#include <snk/ecs/ecs_system.h>
#include <snk/render/rnd_extractor_interface.h>
#include <snk/render/rnd_frame_assembler.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/scn_debug_draw.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstddef>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

// scn::debug_draw (#566): how long an item lives, what bounds a world's list and which views get it.

namespace
{
	namespace dd = scn::debug_draw;
	using draw_function = std::function<void(const entt::registry&)>;

	constexpr glm::vec3 k_from{ 0.f, 0.f, -5.f };
	constexpr glm::vec3 k_to{ 1.f, 0.f, -5.f };
	constexpr float k_long = 1e6f;

	draw_function g_update;
	draw_function g_fixed;
	draw_function g_always;

	void draw_in_update(const entt::registry& world) { if (g_update) g_update(world); }
	void draw_in_fixed_update(const entt::registry& world) { if (g_fixed) g_fixed(world); }
	void draw_in_edit_too(const entt::registry& world) { if (g_always) g_always(world); }

	void one_line(const entt::registry& world) { dd::line(world, k_from, k_to); }

	// The debug lines of each view of the last frame, by the layer of its camera.
	struct line_probe final : rnd::extractor_interface
	{
		struct view
		{
			std::size_t over = 0;
			std::size_t tested = 0;
		};
		std::map<int, view> views;

		void extract(rnd::frame_context& context) override
		{
			views.clear();
			for (const rnd::render_packet_t& packet : context.data.require<std::pmr::vector<rnd::render_packet_t>>()) {
				views[packet.camera.render_priority] = { packet.debug_draws.lines.size(), packet.debug_draws.depth_tested.size() };
			}
		}
	};

	struct debug_draw_fixture : test_util::render_scene_fixture
	{
		debug_draw_fixture() : render_scene_fixture(false)
		{
			auto& systems = storage.require<ecs::system_factory>();
			systems.register_system<&draw_in_update>("debug_draw::update");
			systems.register_system<&draw_in_fixed_update>("debug_draw::fixed", { .phase = ecs::phase::fixed_update });
			systems.register_system<&draw_in_edit_too>("debug_draw::always", { .run_in_edit = true });
			world = &add_drawing_world("main", 0);
			storage.require<rnd::frame_assembler>().add_extractor(probe);
			contexts().set_mode("level", ecs::run_mode::pause);
		}

		~debug_draw_fixture()
		{
			g_update = {};
			g_fixed = {};
			g_always = {};
			contexts().set_metrics(nullptr);
			cfg::set_variable("debug/draw", "true");
			cfg::set_variable("debug/draw_max_lines", "65536");
		}

		scn::context_manager& contexts() { return storage.require<scn::context_manager>(); }

		scn::world_context& add_drawing_world(std::string_view name, int layer)
		{
			auto& added = contexts().create_context("level", name, scn::context_kind::level,
				{ "debug_draw::update", "debug_draw::fixed", "debug_draw::always" });
			add_camera(added, layer, { 0, 0, 64, 64 }, res::tag(res::tag::memory, "__debug_draw_rt_" + std::to_string(layer)));
			return added;
		}

		std::size_t frame(int layer = 0)
		{
			BOOST_REQUIRE_EQUAL(run_frames(1), 1);
			return probe->views[layer].over;
		}

		std::size_t step(int layer = 0)
		{
			contexts().step("level", 1);
			return frame(layer);
		}

		// How many lines one call draws.
		std::size_t lines_of(draw_function call)
		{
			g_update = std::move(call);
			return step();
		}

		scn::world_context* world = nullptr;
		std::shared_ptr<line_probe> probe = std::make_shared<line_probe>();
	};
}

BOOST_FIXTURE_TEST_SUITE(ScnDebugDrawTests, debug_draw_fixture)

BOOST_AUTO_TEST_CASE(AnItemOfAFrame_GoesWithTheNextFrame_AndStaysInPause)
{
	g_update = one_line;
	BOOST_TEST(step() == 1u);
	BOOST_TEST(step() == 1u);
	BOOST_TEST(frame() == 1u);
	BOOST_TEST(frame() == 1u);

	g_update = {};
	BOOST_TEST(step() == 0u);
}

BOOST_AUTO_TEST_CASE(ASystemThatRunsInPause_AddsToTheLastPicture_WithoutPilingUp)
{
	g_update = one_line;
	g_always = one_line;
	BOOST_TEST(step() == 2u);
	BOOST_TEST(frame() == 3u);
	BOOST_TEST(frame() == 3u);

	g_always = {};
	BOOST_TEST(frame() == 2u);
	BOOST_TEST(step() == 1u);
}

BOOST_AUTO_TEST_CASE(AnItemOfAFixedStep_StaysUntilTheNextStep)
{
	g_fixed = one_line;
	BOOST_TEST(step() == 1u);
	BOOST_TEST(step() == 1u);

	// Frames of the game without a fixed step.
	contexts().set_time_scale("level", 0.f);
	contexts().set_mode("level", ecs::run_mode::play);
	BOOST_TEST(frame() == 1u);
	BOOST_TEST(frame() == 1u);

	g_fixed = {};
	BOOST_TEST(step() == 0u);
}

BOOST_AUTO_TEST_CASE(ATimedItem_GoesByTheTimeOfTheWorld)
{
	// A step is 1/60 s: the third one after it is past the end.
	g_update = [](const entt::registry& reg) { dd::line(reg, k_from, k_to, { .seconds = 0.04f }); };
	BOOST_TEST(step() == 1u);
	g_update = {};
	BOOST_TEST(frame() == 1u);
	BOOST_TEST(step() == 1u);
	BOOST_TEST(step() == 1u);
	BOOST_TEST(step() == 0u);
}

BOOST_AUTO_TEST_CASE(ATimedItemDrawnInPause_LivesAFrameOfThePause)
{
	g_update = [](const entt::registry& reg) { dd::line(reg, k_from, k_to, { .seconds = k_long }); };
	BOOST_TEST(step() == 1u);
	g_update = {};
	g_always = [](const entt::registry& reg) { dd::line(reg, k_from, k_to, { .seconds = k_long }); };
	for (int i = 0; i < 3; ++i) BOOST_TEST(frame() == 2u);

	g_always = {};
	BOOST_TEST(frame() == 1u);
	BOOST_TEST(step() == 1u);
}

BOOST_AUTO_TEST_CASE(EachWorld_ShowsItsOwnItems)
{
	add_drawing_world("other", 1);
	g_update = [main = &world->state()](const entt::registry& reg) {
		if (&reg == main) one_line(reg);
	};
	BOOST_TEST(step(0) == 1u);
	BOOST_TEST(probe->views[1].over == 0u);
}

BOOST_AUTO_TEST_CASE(EveryCall_DrawsItsLines)
{
	const auto lines_of_shape = [this](const scn::shape& volume) {
		return lines_of([volume](const entt::registry& reg) { dd::shape(reg, volume); });
	};
	BOOST_TEST(lines_of_shape(scn::shape::make_box({}, glm::vec3{ 1.f })) == 12u);
	BOOST_TEST(lines_of_shape(scn::shape::make_sphere({}, 1.f)) == 96u);
	BOOST_TEST(lines_of_shape(scn::shape::make_capsule({}, { 0.f, 1.f, 0.f }, 0.5f)) == 132u);
	BOOST_TEST(lines_of_shape(scn::shape::make_capsule({}, {}, 0.5f)) == 96u);
	BOOST_TEST(lines_of([](const entt::registry& reg) { dd::arrow(reg, k_from, k_to); }) == 5u);
	BOOST_TEST(lines_of([](const entt::registry& reg) { dd::arrow(reg, k_from, k_from); }) == 1u);
	BOOST_TEST(lines_of([](const entt::registry& reg) { dd::path(reg, std::vector{ k_from, k_to, k_from }); }) == 2u);
	BOOST_TEST(lines_of([](const entt::registry& reg) { dd::path(reg, {}); }) == 0u);
	const auto lines_of_grid = [this](glm::ivec2 cells) {
		return lines_of([cells](const entt::registry& reg) { dd::grid(reg, {}, { 1.f, 0.f, 0.f }, { 0.f, 0.f, 1.f }, cells); });
	};
	BOOST_TEST(lines_of_grid({ 100, 100 }) == 202u);
	BOOST_TEST(lines_of_grid({ 0, 100 }) == 0u);
	BOOST_TEST(lines_of_grid({ -5, 100 }) == 0u);
}

BOOST_AUTO_TEST_CASE(ACoordinateThatIsNoNumber_DrawsNothing)
{
	g_update = [](const entt::registry& reg) {
		dd::line(reg, k_from, glm::vec3{ std::numeric_limits<float>::quiet_NaN() });
		dd::line(reg, glm::vec3{ std::numeric_limits<float>::infinity() }, k_to);
	};
	BOOST_TEST(step() == 0u);
}

// Its lines would all be dropped, so the limit would not end the loops.
BOOST_AUTO_TEST_CASE(AGridThatIsNotFinite_EndsAtOnce)
{
	constexpr float k_nan = std::numeric_limits<float>::quiet_NaN();
	constexpr float k_infinity = std::numeric_limits<float>::infinity();
	constexpr float k_large = std::numeric_limits<float>::max();
	constexpr glm::vec3 x{ 1.f, 0.f, 0.f };
	constexpr glm::vec3 z{ 0.f, 0.f, 1.f };
	g_update = [&](const entt::registry& reg) {
		constexpr glm::ivec2 most{ std::numeric_limits<int>::max() };
		dd::grid(reg, glm::vec3{ k_nan }, x, z, most);
		dd::grid(reg, {}, glm::vec3{ k_infinity }, z, most);
		dd::grid(reg, {}, x, glm::vec3{ k_nan }, most);
		dd::grid(reg, {}, x * k_large, z, most);
		dd::grid(reg, {}, x, z * k_large, most);
		dd::grid(reg, x * k_large, x * (k_large / 4.f), z, { 2, most.y });
	};
	BOOST_TEST(step() == 0u);
}

BOOST_AUTO_TEST_CASE(ALineWithTheDepthTest_IsInAListOfItsOwn)
{
	g_update = [](const entt::registry& reg) {
		one_line(reg);
		dd::shape(reg, scn::shape::make_box({}, glm::vec3{ 1.f }), { .depth_test = true });
	};
	BOOST_TEST(step() == 1u);
	BOOST_TEST(probe->views[0].tested == 12u);
}

BOOST_AUTO_TEST_CASE(LinesOverTheLimitOfTheWorld_AreDropped_CountedAndToldOnce)
{
	std::atomic<int> warnings = 0;
	const engine::log_sink_handle sink = engine::add_log_sink([&](std::string_view, engine::log_level level, std::string_view message) {
		if (level == engine::log_level::warn && message.find("debug/draw_max_lines") != std::string_view::npos) ++warnings;
	});
	ds::frame_metrics::time_point now{};
	ds::frame_metrics metrics([&now] { return now; });
	contexts().set_metrics(&metrics);
	cfg::set_variable("debug/draw_max_lines", "10");

	metrics.watch();
	metrics.begin_frame();
	g_update = [](const entt::registry& reg) { dd::grid(reg, {}, { 1.f, 0.f, 0.f }, { 0.f, 0.f, 1.f }, { 9, 4 }); };
	BOOST_TEST(step() == 10u);
	now += std::chrono::milliseconds{ 600 };
	metrics.begin_frame();
	BOOST_REQUIRE(metrics.window());
	BOOST_TEST(metrics.window()->debug_lines == 10.f);
	BOOST_TEST(metrics.window()->debug_lines_dropped == 5.f);

	// Ends at once, though no loop could.
	constexpr int k_most = std::numeric_limits<int>::max();
	g_update = [](const entt::registry& reg) { dd::grid(reg, {}, { 1.f, 0.f, 0.f }, { 0.f, 0.f, 1.f }, { k_most, k_most }); };
	BOOST_TEST(step() == 10u);
	BOOST_TEST(warnings == 1);
	contexts().set_metrics(nullptr);
}

BOOST_AUTO_TEST_CASE(SwitchedOff_NothingIsShown_AndNothingComesBack)
{
	g_update = [](const entt::registry& reg) { dd::line(reg, k_from, k_to, { .seconds = k_long }); };
	BOOST_TEST(step() == 1u);
	BOOST_TEST(dd::enabled(world->state()));

	cfg::set_variable("debug/draw", "false");
	BOOST_TEST(!dd::enabled(world->state()));
	BOOST_TEST(step() == 0u);

	g_update = {};
	cfg::set_variable("debug/draw", "true");
	BOOST_TEST(step() == 0u);
}

BOOST_AUTO_TEST_CASE(ACallFromAnotherThread_IsRefusedWithOneError)
{
	std::atomic<int> errors = 0;
	const engine::log_sink_handle sink = engine::add_log_sink([&](std::string_view, engine::log_level level, std::string_view message) {
		if (level == engine::log_level::error && message.find("debug_draw: main thread only") != std::string_view::npos) ++errors;
	});
	std::thread other([this] {
		one_line(world->state());
		one_line(world->state());
	});
	other.join();
	BOOST_TEST(frame() == 0u);
	BOOST_TEST(errors == 1);
}

BOOST_AUTO_TEST_CASE(ARegistryThatIsNoWorld_TakesNothing)
{
	const entt::registry alone;
	BOOST_TEST(!dd::enabled(alone));
	one_line(alone);
}

BOOST_AUTO_TEST_CASE(ALevelLoad_TakesTheTimedItemsAway)
{
	dd::line(world->state(), k_from, k_to, { .seconds = k_long });
	BOOST_TEST(frame() == 1u);
	world->reset_time();
	BOOST_TEST(frame() == 0u);
}

#if SNK_TEST_COUNTS_HEAP
// Against the same frames with the debug draw off: a frame of a world writes its times into the registry's ctx, which takes
// each from the heap.
BOOST_AUTO_TEST_CASE(TheDebugDraw_AddsNoAllocationToAFrame_WithoutItemsAndWithAWarmList)
{
	contexts().set_mode("level", ecs::run_mode::play);
	const auto allocations = [this](const draw_function& draw) {
		const auto one_frame = [&] {
			world->begin_frame(std::chrono::duration<float>(0.016f));
			draw(world->state());
		};
		for (int i = 0; i < 4; ++i) one_frame();
		test_util::heap_allocation_counter heap;
		for (int i = 0; i < 4; ++i) one_frame();
		heap.stop();
		return heap.count();
	};
	const draw_function nothing = [](const entt::registry&) {};
	const draw_function items = [](const entt::registry& reg) {
		one_line(reg);
		dd::line(reg, k_from, k_to, { .seconds = 0.001f });
		dd::text(reg, k_from, "a label longer than what a string holds in itself");
	};
	cfg::set_variable("debug/draw", "false");
	const std::size_t without = allocations(nothing);
	cfg::set_variable("debug/draw", "true");
	BOOST_TEST(allocations(nothing) == without, test_util::heap_allocation_report());
	BOOST_TEST(allocations(items) == without, test_util::heap_allocation_report());
}
#endif

// What a label lives by is what a line does; its letters need a font (app_engine_null_backend_text_extract_tests.cpp).
BOOST_AUTO_TEST_CASE(ALabelAlone_TakesNoLines)
{
	g_update = [](const entt::registry& reg) { dd::text(reg, k_from, "label"); };
	BOOST_TEST(step() == 0u);
	BOOST_TEST(probe->views[0].tested == 0u);
}

BOOST_AUTO_TEST_SUITE_END()
