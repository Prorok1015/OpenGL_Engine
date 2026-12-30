#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "heap_allocation_counter.hpp"
#include <snk/common/mem_allocator.h>
#include <snk/ecs/ecs_system.h>
#include <snk/input/inp_events.hpp>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_level_desc.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_text.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/scene/ui/scn_ui_line.h>
#include <snk/scene/ui/scn_ui_style.h>
#include <boost/json.hpp>
#include <entt/entt.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <optional>
#include <format>
#include <string>
#include <string_view>
#include <utility>

// #1635 US-67-G PR 1: anchors and offsets of a world's UI layout, the scale of its root and the input_capture it writes.

namespace {

constexpr auto one_frame = std::chrono::duration<float>(0.016f);

constexpr const char* k_image = R"({"__type":"ui_image_desc","texture":"res://ui/panel.txm.desc","uv_rect":[0.5,0,0.5,1],
	"color":[1,0.5,0.25,0.75],"border":[1,2,3,4],"uv_border":[0.1,0.2,0.3,0.4],"premultiplied":true,"size":[5,6]})";

constexpr const char* k_camera = R"({"name":"cam","components":{"camera":{"__type":"camera_desc","__version":2}}})";

std::string anchor(std::string_view min, std::string_view max, std::string_view offset_min, std::string_view offset_max)
{
	return std::format(R"("a":{{"__type":"ui_anchor_desc","min":{},"max":{},"offset_min":{},"offset_max":{}}})", min, max,
		offset_min, offset_max);
}

// A HUD corner, a stretched panel with a child anchored inside it, and a centred modal under one root.
std::string ui_tree(std::string_view root_name = "layout")
{
	return std::format(R"({{"name":"{}","components":{{"root":{{"__type":"ui_root_desc"}}}},"children":[
		{{"name":"hud","components":{{{},"cap":{{"__type":"ui_capture_desc"}}}}}},
		{{"name":"panel","components":{{{}}},"children":[
			{{"name":"inner","components":{{{}}}}}]}},
		{{"name":"modal","components":{{{},"cap":{{"__type":"ui_capture_desc","keyboard":true}}}}}}]}})",
		root_name, anchor("[1,0]", "[1,0]", "[-200,10]", "[-10,60]"), anchor("[0,0]", "[1,1]", "[20,20]", "[-20,-20]"),
		anchor("[0,0]", "[0.5,1]", "[10,10]", "[-10,-10]"), anchor("[0.5,0.5]", "[0.5,0.5]", "[-300,-200]", "[300,200]"));
}

std::string clip_tree()
{
	constexpr std::string_view clip = R"("clip":{"__type":"ui_clip_desc"})";
	return std::format(R"({},{{"name":"layout","components":{{"root":{{"__type":"ui_root_desc","size":[1000,1000]}}}},"children":[
		{{"name":"beside","components":{{{}}}}},
		{{"name":"list","components":{{{},{}}},"children":[
			{{"name":"row","components":{{{}}}}},
			{{"name":"gone","components":{{{},{}}},"children":[{{"name":"lost","components":{{{}}}}}]}},
			{{"name":"inner","components":{{{},{}}},"children":[{{"name":"cell","components":{{{}}}}}]}}]}}]}})", k_camera,
		anchor("[0,0]", "[1,1]", "[0,0]", "[0,0]"), anchor("[0,0]", "[0,0]", "[100,200]", "[500,600]"), clip,
		anchor("[0,0]", "[1,0]", "[0,300]", "[0,500]"), anchor("[0,0]", "[1,0]", "[0,900]", "[0,950]"),
		clip, anchor("[0,0]", "[1,1]", "[0,0]", "[0,0]"),
		anchor("[0,0]", "[0,0]", "[200,-100]", "[600,200]"), clip, anchor("[0,0]", "[1,1]", "[-50,-50]", "[50,50]"));
}

std::string level_with(std::string_view nodes)
{
	return std::format(R"({{"__type":"level_desc","__version":2,"name":"lv","worlds":[
		{{"__type":"world_desc","__version":5,"name":"ui","systems":["scn::ui_layout"],"children":[{}]}}]}})", nodes);
}

std::string area_tree()
{
	return std::format(R"({},{{"name":"layout","components":{{"root":{{"__type":"ui_root_desc","size":[1000,1000]}}}},"children":[
		{{"name":"area","components":{{{},"clip":{{"__type":"ui_clip_desc"}},"scroll":{{"__type":"ui_scroll_area_desc","content":[600,300]}}}},"children":[
			{{"name":"dot","components":{{{}}}}}]}}]}})", k_camera,
		anchor("[0,0]", "[0,0]", "[100,200]", "[500,600]"), anchor("[0,0]", "[0,0]", "[10,20]", "[30,40]"));
}

bool near(float a, float b)
{
	return std::abs(a - b) < 0.05f;
}

#if SNK_TEST_COUNTS_HEAP
std::optional<test_util::heap_allocation_counter> layout_heap;
std::size_t layout_allocations = 0;
std::string layout_report;
int layout_runs = 0;

void count_begin(entt::registry&) { layout_heap.emplace(); }

// The first frames warm up: storages, the remembered rows.
void count_end(entt::registry&)
{
	layout_heap->stop();
	if (++layout_runs > 3) {
		layout_allocations += layout_heap->count();
		if (layout_heap->count() != 0) layout_report = test_util::heap_allocation_report();
	}
	layout_heap.reset();
}
#endif

struct layout_fixture : test_util::scene_env
{
	layout_fixture() : set("level", nullptr)
	{
		scn::init_ui_layout_system(sf);
		set.set_base_services(sf, *assembler, *rs);
	}

	void load_level(const std::string& text)
	{
		level = load<scn::level_desc>(put("lv.desc", text));
		set.load_from_desc(*level, sf, *assembler);
	}

	void frames(int count)
	{
		for (int i = 0; i < count; ++i) {
			set.update(one_frame);
			pump();
		}
	}

	entt::registry& reg() { return set.get("ui").state(); }

	entt::entity node(std::string_view name)
	{
		for (auto&& [e, named] : reg().view<scn::name_component>().each()) {
			if (named.name == name) return e;
		}
		BOOST_FAIL(std::format("no node '{}'", name));
		return entt::null;
	}

	scn::viewport& viewport() { return reg().get<scn::camera_component>(node("cam")).m_viewport; }

	glm::vec2& root_size() { return reg().get<scn::ui_root>(node("layout")).size; }

	std::uint64_t generation() { return reg().ctx().get<scn::ui_layout_state>().generation; }

	// The element's rect in pixels of the camera's viewport.
	scn::ui_rect pixels(std::string_view name)
	{
		const scn::ui_rect& rect = reg().get<scn::ui_rect>(node(name));
		const glm::vec2 to_px = glm::vec2{ viewport().size } / root_size();
		return { rect.min * to_px, rect.max * to_px };
	}

	void check_px(std::string_view name, glm::vec2 min, glm::vec2 max)
	{
		const scn::ui_rect px = pixels(name);
		BOOST_TEST_CONTEXT(name << " " << px.min.x << "," << px.min.y << " .. " << px.max.x << "," << px.max.y) {
			BOOST_TEST(near(px.min.x, min.x));
			BOOST_TEST(near(px.min.y, min.y));
			BOOST_TEST(near(px.max.x, max.x));
			BOOST_TEST(near(px.max.y, max.y));
		}
	}

	const scn::ui_clip_rect& clip(std::string_view name) { return reg().get<scn::ui_clip_rect>(node(name)); }

	const std::vector<std::string>* problem_rows()
	{
		const auto* problems = reg().ctx().find<scn::ui_layout_problems>();
		return problems ? &problems->rows : nullptr;
	}

	ecs::system_factory sf;
	scn::context_set set;
	std::shared_ptr<scn::level_desc> level;
};

}

BOOST_FIXTURE_TEST_SUITE(UiLayoutTests, layout_fixture)

BOOST_AUTO_TEST_CASE(AScrollAreaShiftsItsChildrenByTheOffsetItKeepsWithinTheContent)
{
	load_level(level_with(area_tree()));
	frames(2);
	const entt::entity area = node("area");
	// 600 x 300 of content in 400 x 400: nothing to scroll down.
	BOOST_TEST((reg().get<scn::ui_scroll_area>(area).max == glm::vec2{ 200.f, 0.f }));

	reg().patch<scn::ui_scroll_area>(area, [](scn::ui_scroll_area& scroll) { scroll.offset = { 50.f, 70.f }; });
	frames(1);
	BOOST_TEST((reg().get<scn::ui_scroll_area>(area).offset == glm::vec2{ 50.f, 0.f }));
	BOOST_TEST((reg().get<scn::ui_rect>(node("dot")) == scn::ui_rect{ { 60.f, 220.f }, { 80.f, 240.f } }));
	BOOST_TEST((reg().get<scn::ui_rect>(area) == scn::ui_rect{ { 100.f, 200.f }, { 500.f, 600.f } }));
	BOOST_TEST((clip("dot") == scn::ui_clip_rect{ { 100.f, 200.f }, { 500.f, 600.f } }));

	// The middle of the area 400 units wide at x = 1000: as far as the content goes.
	BOOST_TEST(scn::ui_scroll_area_to(reg(), area, { 1000.f, 0.f }));
	BOOST_TEST((reg().get<scn::ui_scroll_area>(area).offset == glm::vec2{ 200.f, 0.f }));
	BOOST_TEST(scn::ui_scroll_area_to(reg(), area, { 300.f, 0.f }));
	BOOST_TEST((reg().get<scn::ui_scroll_area>(area).offset == glm::vec2{ 100.f, 0.f }));
	BOOST_TEST(!scn::ui_scroll_area_to(reg(), node("dot"), { 0.f, 0.f }));
}

BOOST_AUTO_TEST_CASE(AChangedColourOfALineAsksTheCameraToRedraw)
{
	load_level(level_with(std::format("{},{}", k_camera, area_tree())));
	viewport().size = { 1000, 1000 };
	auto& world = reg();
	world.emplace<scn::camera_pipeline>(node("cam")).refresh = scn::camera_refresh::on_request;
	world.emplace<scn::ui_line>(node("dot"), scn::ui_line{ .points = { { 0.f, 0.f }, { 10.f, 10.f } } });
	frames(2);
	world.get<scn::camera_pipeline>(node("cam")).redraw = false;

	world.patch<scn::ui_line>(node("dot"), [](scn::ui_line& line) { line.color = { 1.f, 0.f, 0.f, 1.f }; });
	BOOST_TEST(world.get<scn::camera_pipeline>(node("cam")).redraw);
}

BOOST_AUTO_TEST_CASE(AContentThatIsNoNumberIsNotWrittenEveryFrame)
{
	load_level(level_with(area_tree()));
	frames(2);
	const entt::entity area = node("area");
	reg().patch<scn::ui_scroll_area>(area, [](scn::ui_scroll_area& scroll) { scroll.content = { std::nanf(""), 800.f }; });
	frames(2);
	BOOST_TEST((reg().get<scn::ui_scroll_area>(area).max == glm::vec2{ 0.f, 400.f }));
	int written = 0;
	struct counter { static void on(int& out, entt::registry&, entt::entity) { ++out; } };
	reg().on_update<scn::ui_scroll_area>().connect<&counter::on>(written);
	frames(3);
	BOOST_TEST(written == 0);
}

BOOST_AUTO_TEST_CASE(scale_and_root_size)
{
	BOOST_TEST(scn::ui_scale(1080.f) == 1.f);
	BOOST_TEST(near(scn::ui_scale(1440.f), 1440.f / 1080.f));
	BOOST_TEST(near(scn::ui_scale(1080.f, 1080.f, 1.5f), 1.5f));
	BOOST_TEST(near(scn::ui_scale(720.f, 720.f, 2.f), 2.f));
	const glm::vec2 size = scn::ui_root_size_for({ 1920, 1080 }, 1.5f);
	BOOST_TEST(near(size.x, 1280.f));
	BOOST_TEST(near(size.y, 720.f));
	BOOST_TEST((scn::ui_root_size_for({ 2560, 1080 }, 1.f) == glm::vec2{ 2560.f, 1080.f }));
}

// The aspect ratios of AC04 at 100 % and 150 %: story D sets ui_root.size = viewport / scale, emulated here.
BOOST_AUTO_TEST_CASE(anchors_hold_across_aspect_ratios_and_scales)
{
	load_level(level_with(std::format("{},{}", k_camera, ui_tree())));
	const glm::ivec2 viewports[] = { { 1920, 1080 }, { 1920, 1200 }, { 2560, 1080 }, { 1440, 1080 } };
	for (const glm::ivec2 vp : viewports) {
		for (const float player : { 1.f, 1.5f }) {
			BOOST_TEST_CONTEXT(vp.x << "x" << vp.y << " at " << player) {
				const float s = scn::ui_scale(static_cast<float>(vp.y), 1080.f, player);
				viewport().size = vp;
				root_size() = scn::ui_root_size_for(vp, s);
				frames(1);
				const glm::vec2 v{ vp };
				check_px("hud", { v.x - 200.f * s, 10.f * s }, { v.x - 10.f * s, 60.f * s });
				check_px("panel", glm::vec2{ 20.f * s }, v - 20.f * s);
				check_px("modal", v * 0.5f - glm::vec2{ 300.f, 200.f } * s, v * 0.5f + glm::vec2{ 300.f, 200.f } * s);
				const glm::vec2 panel_min{ 20.f * s };
				const glm::vec2 panel_max = v - 20.f * s;
				check_px("inner", panel_min + 10.f * s,
					{ panel_min.x + (panel_max.x - panel_min.x) * 0.5f - 10.f * s, panel_max.y - 10.f * s });
			}
		}
	}
}

BOOST_AUTO_TEST_CASE(pixels_at_21_9_and_150_percent)
{
	load_level(level_with(std::format("{},{}", k_camera, ui_tree())));
	viewport().size = { 2560, 1080 };
	root_size() = scn::ui_root_size_for({ 2560, 1080 }, scn::ui_scale(1080.f, 1080.f, 1.5f));
	frames(1);
	check_px("hud", { 2260.f, 15.f }, { 2545.f, 90.f });
	check_px("panel", { 30.f, 30.f }, { 2530.f, 1050.f });
	check_px("inner", { 45.f, 45.f }, { 1265.f, 1035.f });
	check_px("modal", { 830.f, 240.f }, { 1730.f, 840.f });
}

BOOST_AUTO_TEST_CASE(pixels_at_4_3_and_100_percent)
{
	load_level(level_with(std::format("{},{}", k_camera, ui_tree())));
	viewport().size = { 1440, 1080 };
	root_size() = scn::ui_root_size_for({ 1440, 1080 }, scn::ui_scale(1080.f, 1080.f, 1.f));
	frames(1);
	check_px("hud", { 1240.f, 10.f }, { 1430.f, 60.f });
	check_px("panel", { 20.f, 20.f }, { 1420.f, 1060.f });
	check_px("inner", { 30.f, 30.f }, { 710.f, 1050.f });
	check_px("modal", { 420.f, 340.f }, { 1020.f, 740.f });
	const auto& regions = reg().ctx().get<inp::input_capture>().regions;
	BOOST_REQUIRE_EQUAL(regions.size(), 2u);
	BOOST_TEST((regions[0] == glm::ivec4{ 1240, 10, 1429, 59 }));
	BOOST_TEST((regions[1] == glm::ivec4{ 420, 340, 1019, 739 }));
}

BOOST_AUTO_TEST_CASE(nested_four_levels_deep)
{
	const std::string inset = anchor("[0,0]", "[1,1]", "[10,10]", "[-10,-10]");
	load_level(level_with(std::format(R"({},{{"name":"layout","components":{{"root":{{"__type":"ui_root_desc","size":[1000,500]}}}},
		"children":[{{"name":"l1","components":{{{}}},"children":[{{"name":"l2","components":{{{}}},"children":[
		{{"name":"l3","components":{{{}}},"children":[{{"name":"l4","components":{{{}}}}}]}}]}}]}}]}})", k_camera, inset, inset,
		inset, anchor("[0.5,0.5]", "[0.5,0.5]", "[-5,-5]", "[5,5]"))));
	viewport().size = { 1000, 500 };
	frames(1);
	check_px("l1", { 10.f, 10.f }, { 990.f, 490.f });
	check_px("l2", { 20.f, 20.f }, { 980.f, 480.f });
	check_px("l3", { 30.f, 30.f }, { 970.f, 470.f });
	check_px("l4", { 495.f, 245.f }, { 505.f, 255.f });
}

// The editor adds a parentless camera to the world it shows: it is not the world's camera.
BOOST_AUTO_TEST_CASE(a_camera_outside_the_node_tree_is_not_used)
{
	load_level(level_with(ui_tree()));
	scn::camera_component editor_camera;
	editor_camera.m_viewport.size = { 800, 600 };
	reg().emplace<scn::camera_component>(reg().create(), editor_camera);
	frames(1);
	BOOST_TEST(reg().view<scn::ui_rect>().empty());
	BOOST_REQUIRE(problem_rows());
	BOOST_REQUIRE_EQUAL(problem_rows()->size(), 1u);
	BOOST_TEST(problem_rows()->front().find("ui_root without a camera") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(the_tree_camera_wins_over_a_parentless_one)
{
	load_level(level_with(std::format("{},{}", k_camera, ui_tree())));
	scn::camera_component editor_camera;
	editor_camera.m_viewport.size = { 3840, 2160 };
	reg().emplace<scn::camera_component>(reg().create(), editor_camera);
	viewport().size = { 1920, 1080 };
	frames(1);
	BOOST_TEST(!problem_rows());
	const auto& regions = reg().ctx().get<inp::input_capture>().regions;
	BOOST_REQUIRE_EQUAL(regions.size(), 2u);
	BOOST_TEST((regions[0] == glm::ivec4{ 1720, 10, 1909, 59 }));
}

BOOST_AUTO_TEST_CASE(a_root_size_not_positive_is_a_problem_and_stays_still)
{
	load_level(level_with(std::format("{},{}", k_camera, ui_tree())));
	viewport().size = { 1920, 1080 };
	frames(1);
	BOOST_REQUIRE(!reg().view<scn::ui_rect>().empty());

	root_size() = { 0.f, 0.f };
	frames(1);
	BOOST_TEST(reg().view<scn::ui_rect>().empty());
	BOOST_REQUIRE(problem_rows());
	BOOST_REQUIRE_EQUAL(problem_rows()->size(), 1u);
	BOOST_TEST(problem_rows()->front().find("size is not positive") != std::string::npos);
	const std::uint64_t layout = generation();
	const std::uint64_t rows = reg().ctx().get<scn::ui_layout_problems>().generation;
	frames(3);
	BOOST_TEST(generation() == layout);
	BOOST_TEST(reg().ctx().get<scn::ui_layout_problems>().generation == rows);

	root_size() = { std::nanf(""), 1080.f };
	frames(3);
	BOOST_TEST(reg().view<scn::ui_rect>().empty());
	BOOST_TEST(generation() == layout);
	BOOST_TEST(reg().ctx().get<scn::ui_layout_problems>().generation == rows);
	BOOST_TEST(problem_rows()->size() == 1u);

	root_size() = { 1920.f, 1080.f };
	frames(1);
	BOOST_TEST(generation() > layout);
	BOOST_TEST(problem_rows()->empty());
	BOOST_TEST(reg().all_of<scn::ui_rect>(node("hud")));
}

BOOST_AUTO_TEST_CASE(a_non_finite_anchor_gets_no_rect)
{
	load_level(level_with(std::format("{},{}", k_camera, ui_tree())));
	viewport().size = { 1920, 1080 };
	frames(1);
	BOOST_REQUIRE(reg().all_of<scn::ui_rect>(node("hud")));

	reg().patch<scn::ui_anchor>(node("hud"), [](scn::ui_anchor& a) { a.offset_min.x = std::numeric_limits<float>::infinity(); });
	frames(1);
	BOOST_TEST(!reg().all_of<scn::ui_rect>(node("hud")));
	BOOST_TEST(reg().all_of<scn::ui_rect>(node("modal")));
	const std::uint64_t last = generation();
	frames(3);
	BOOST_TEST(generation() == last);
	BOOST_TEST(reg().ctx().get<inp::input_capture>().regions.size() == 1u);
}

BOOST_AUTO_TEST_CASE(an_element_without_an_anchor_passes_its_parent_rect_through)
{
	load_level(level_with(std::format(R"({},{{"name":"layout","components":{{"root":{{"__type":"ui_root_desc","size":[1000,500]}}}},
		"children":[{{"name":"plain","children":[{{"name":"leaf","components":{{{}}}}}]}}]}})", k_camera,
		anchor("[0,0]", "[1,1]", "[1,2]", "[-3,-4]"))));
	viewport().size = { 1000, 500 };
	frames(1);
	BOOST_TEST(!reg().all_of<scn::ui_rect>(node("plain")));
	BOOST_TEST(!reg().all_of<scn::ui_rect>(node("layout")));
	check_px("leaf", { 1.f, 2.f }, { 997.f, 496.f });
}

BOOST_AUTO_TEST_CASE(input_capture_is_written_for_the_next_routing)
{
	load_level(level_with(std::format("{},{}", k_camera, ui_tree())));
	viewport().size = { 1920, 1080 };
	BOOST_TEST(!reg().ctx().contains<inp::input_capture>());

	frames(1);
	const auto* capture = reg().ctx().find<inp::input_capture>();
	BOOST_REQUIRE(capture);
	// Bounds included: the HUD covers x 1720..1909, y 10..59; the modal is 600x400 in the centre.
	BOOST_REQUIRE_EQUAL(capture->regions.size(), 2u);
	BOOST_TEST((capture->regions[0] == glm::ivec4{ 1720, 10, 1909, 59 }));
	BOOST_TEST((capture->regions[1] == glm::ivec4{ 660, 340, 1259, 739 }));
	BOOST_TEST(capture->keyboard);

	// Regions stay in the viewport's own pixels while it is offset: story F adds the offset where the display routes.
	viewport().lefttop = { 100, 50 };
	frames(1);
	BOOST_TEST((reg().ctx().get<inp::input_capture>().regions[0] == glm::ivec4{ 1720, 10, 1909, 59 }));

	// At twice the pixels per unit a region doubles.
	viewport().size = { 3840, 2160 };
	frames(1);
	BOOST_TEST((reg().ctx().get<inp::input_capture>().regions[0] == glm::ivec4{ 3440, 20, 3819, 119 }));

	// A zero viewport captures nothing; the keyboard still follows ui_capture.
	viewport().size = { 0, 0 };
	frames(1);
	BOOST_TEST(reg().ctx().get<inp::input_capture>().regions.empty());
	BOOST_TEST(reg().ctx().get<inp::input_capture>().keyboard);
}

BOOST_AUTO_TEST_CASE(without_ui_capture_no_capture_is_written)
{
	load_level(level_with(std::format(R"({},{{"name":"layout","components":{{"root":{{"__type":"ui_root_desc"}}}},
		"children":[{{"name":"panel","components":{{{}}}}}]}})", k_camera, anchor("[0,0]", "[1,1]", "[0,0]", "[0,0]"))));
	viewport().size = { 1920, 1080 };
	frames(1);
	BOOST_TEST(reg().all_of<scn::ui_rect>(node("panel")));
	BOOST_TEST(!reg().ctx().contains<inp::input_capture>());
}

BOOST_AUTO_TEST_CASE(capture_is_cleared_when_the_root_goes)
{
	load_level(level_with(std::format("{},{}", k_camera, ui_tree())));
	viewport().size = { 1920, 1080 };
	frames(1);
	BOOST_REQUIRE(!reg().ctx().get<inp::input_capture>().regions.empty());

	reg().remove<scn::ui_root>(node("layout"));
	frames(1);
	BOOST_TEST(reg().ctx().get<inp::input_capture>().regions.empty());
	BOOST_TEST(!reg().ctx().get<inp::input_capture>().keyboard);
	BOOST_TEST(reg().view<scn::ui_rect>().empty());
}

BOOST_AUTO_TEST_CASE(generation_moves_only_on_change)
{
	load_level(level_with(std::format("{},{}", k_camera, ui_tree())));
	viewport().size = { 1920, 1080 };
	frames(1);
	std::uint64_t last = generation();
	BOOST_TEST(last > 0u);

	frames(2);
	BOOST_TEST(generation() == last);

	viewport().size = { 2560, 1080 };
	frames(1);
	BOOST_TEST(generation() > last);
	last = generation();

	root_size() = { 2560.f, 1080.f };
	frames(1);
	BOOST_TEST(generation() > last);
	last = generation();

	reg().patch<scn::ui_anchor>(node("modal"), [](scn::ui_anchor& a) { a.offset_max.x += 10.f; });
	frames(1);
	BOOST_TEST(generation() > last);
	last = generation();

	reg().destroy(node("hud"));
	frames(1);
	BOOST_TEST(generation() > last);
	last = generation();

	frames(1);
	BOOST_TEST(generation() == last);
}

// The views of an on_request camera are drawn again only when asked (EPIC-85 section 3.4).
BOOST_AUTO_TEST_CASE(a_changed_layout_asks_every_camera_of_the_world_to_redraw)
{
	load_level(level_with(std::format(R"({},{{"name":"second","components":{{"camera":{{"__type":"camera_desc","__version":2}}}}}},
		{{"name":"plain","components":{{"camera":{{"__type":"camera_desc","__version":2}}}}}},{})", k_camera, ui_tree())));
	viewport().size = { 1920, 1080 };
	for (const char* name : { "cam", "second" }) reg().emplace<scn::camera_pipeline>(node(name)).refresh = scn::camera_refresh::on_request;
	// What the renderer does after it drew the view.
	const auto asked = [&](std::string_view name) { return std::exchange(reg().get<scn::camera_pipeline>(node(name)).redraw, false); };
	frames(1);
	BOOST_TEST(asked("cam"));
	BOOST_TEST(asked("second"));

	frames(3);
	BOOST_TEST(!asked("cam"));
	BOOST_TEST(!asked("second"));

	reg().get<scn::ui_anchor>(node("hud")).offset_min.x -= 10.f;
	frames(1);
	BOOST_TEST(asked("cam"));
	BOOST_TEST(asked("second"));

	viewport().size = { 1280, 720 };
	frames(1);
	BOOST_TEST(asked("cam"));

	reg().remove<scn::ui_root>(node("layout"));
	frames(1);
	BOOST_TEST(asked("cam"));
	BOOST_TEST(!reg().all_of<scn::camera_pipeline>(node("plain")));
}

// Edit previews the layout; only Play routes input to the world (UI_SURFACES 5.3).
BOOST_AUTO_TEST_CASE(edit_lays_out_without_capture)
{
	load_level(level_with(std::format("{},{}", k_camera, ui_tree())));
	set.set_mode(ecs::run_mode::edit);
	viewport().size = { 1920, 1080 };
	frames(1);
	BOOST_TEST(reg().all_of<scn::ui_rect>(node("hud")));
	const auto* capture = reg().ctx().find<inp::input_capture>();
	BOOST_TEST((!capture || capture->regions.empty()));

	set.set_mode(ecs::run_mode::play);
	frames(1);
	BOOST_REQUIRE(reg().ctx().contains<inp::input_capture>());
	BOOST_TEST(reg().ctx().get<inp::input_capture>().regions.size() == 2u);

	set.set_mode(ecs::run_mode::edit);
	frames(1);
	BOOST_TEST(reg().ctx().get<inp::input_capture>().regions.empty());
	BOOST_TEST(!reg().ctx().get<inp::input_capture>().keyboard);
	BOOST_TEST(reg().all_of<scn::ui_rect>(node("hud")));
}

BOOST_AUTO_TEST_CASE(a_second_root_is_a_problem_and_is_not_laid_out)
{
	load_level(level_with(std::format(R"({},{},{{"name":"extra","components":{{"root":{{"__type":"ui_root_desc"}}}},
		"children":[{{"name":"other","components":{{{}}}}}]}})", k_camera, ui_tree(), anchor("[0,0]", "[1,1]", "[0,0]", "[0,0]"))));
	viewport().size = { 1920, 1080 };
	frames(1);
	BOOST_TEST(reg().all_of<scn::ui_rect>(node("hud")));
	BOOST_TEST(!reg().all_of<scn::ui_rect>(node("other")));
	const auto* rows = problem_rows();
	BOOST_REQUIRE(rows);
	BOOST_REQUIRE_EQUAL(rows->size(), 1u);
	BOOST_TEST(rows->front().find("a second ui_root 'extra'") != std::string::npos);
	const std::uint64_t seen = reg().ctx().get<scn::ui_layout_problems>().generation;
	const std::uint64_t layout = generation();

	frames(4);
	BOOST_TEST(reg().ctx().get<scn::ui_layout_problems>().generation == seen);
	BOOST_TEST(generation() == layout);

	reg().remove<scn::ui_root>(node("extra"));
	frames(1);
	BOOST_TEST(problem_rows()->empty());
	BOOST_TEST(reg().ctx().get<scn::ui_layout_problems>().generation > seen);
}

BOOST_AUTO_TEST_CASE(a_root_without_a_camera_is_a_problem_and_nothing_is_laid_out)
{
	load_level(level_with(ui_tree()));
	frames(1);
	BOOST_TEST(reg().view<scn::ui_rect>().empty());
	BOOST_TEST(!reg().ctx().contains<inp::input_capture>());
	const auto* rows = problem_rows();
	BOOST_REQUIRE(rows);
	BOOST_REQUIRE_EQUAL(rows->size(), 1u);
	BOOST_TEST(rows->front().find("ui_root without a camera") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(a_world_without_a_root_gets_nothing)
{
	load_level(level_with(k_camera));
	frames(2);
	BOOST_TEST(!reg().ctx().contains<scn::ui_layout_state>());
	BOOST_TEST(!reg().ctx().contains<scn::ui_layout_problems>());
	BOOST_TEST(!reg().ctx().contains<inp::input_capture>());
}

BOOST_AUTO_TEST_CASE(descs_spawn_their_components_and_round_trip)
{
	const auto tag = put("ui.prefab.desc", R"({"__type":"prefab_desc","__version":5,"children":[
		{"__id":"00000000000000d1","name":"n","components":{
			"root":{"__type":"ui_root_desc","size":[800,600]},
			"a":{"__type":"ui_anchor_desc","min":[0.25,0.5],"max":[1,1],"offset_min":[1,2],"offset_max":[3,4],"pivot":[0,1]},
			"cap":{"__type":"ui_capture_desc","keyboard":true,"disabled":true}}}]})");
	entt::registry world;
	scn::assemble_prefab(*assembler, world, world.create(), *load<scn::prefab_desc>(tag), "ui", tag);
	const auto roots = world.view<scn::ui_root>();
	BOOST_REQUIRE_EQUAL(roots.size(), 1u);
	const entt::entity e = roots.front();
	BOOST_TEST((world.get<scn::ui_root>(e).size == glm::vec2{ 800.f, 600.f }));
	const scn::ui_anchor& a = world.get<scn::ui_anchor>(e);
	BOOST_TEST((a.min == glm::vec2{ 0.25f, 0.5f }));
	BOOST_TEST((a.max == glm::vec2{ 1.f, 1.f }));
	BOOST_TEST((a.offset_min == glm::vec2{ 1.f, 2.f }));
	BOOST_TEST((a.offset_max == glm::vec2{ 3.f, 4.f }));
	BOOST_TEST((a.pivot == glm::vec2{ 0.f, 1.f }));
	BOOST_TEST(world.get<scn::ui_capture>(e).keyboard);
	BOOST_TEST(world.get<scn::ui_capture>(e).disabled);

	// Written and read back, a desc keeps its values; the defaults come back as the defaults.
	const auto anchor_desc = load<scn::ui_anchor_desc>(put("a.desc",
		R"({"__type":"ui_anchor_desc","min":[0.25,0.5],"offset_max":[3,4]})"));
	boost::json::object out;
	anchor_desc->serialize(out);
	scn::ui_anchor_desc back;
	back.deserialize(*descs, out);
	BOOST_TEST((back.min == glm::vec2{ 0.25f, 0.5f }));
	BOOST_TEST((back.max == glm::vec2{ 0.f }));
	BOOST_TEST((back.offset_max == glm::vec2{ 3.f, 4.f }));
	BOOST_TEST((back.pivot == glm::vec2{ 0.5f }));

	// A desc the system creates writes what a default one writes.
	for (std::string_view type : { scn::ui_root_desc::__type, scn::ui_anchor_desc::__type, scn::ui_capture_desc::__type }) {
		const auto created = descs->create_instance(type, res::tag{});
		BOOST_REQUIRE_MESSAGE(created, type);
		boost::json::object written;
		created->serialize(written);
		boost::json::object expected;
		if (type == scn::ui_root_desc::__type) scn::ui_root_desc{}.serialize(expected);
		if (type == scn::ui_anchor_desc::__type) scn::ui_anchor_desc{}.serialize(expected);
		if (type == scn::ui_capture_desc::__type) scn::ui_capture_desc{}.serialize(expected);
		BOOST_TEST(boost::json::serialize(written) == boost::json::serialize(expected), type);
	}
	scn::ui_root_desc root_back;
	boost::json::object root_out;
	scn::ui_root_desc{}.serialize(root_out);
	root_back.deserialize(*descs, root_out);
	BOOST_TEST((root_back.size == glm::vec2{ 1920.f, 1080.f }));
}

// #1786
BOOST_AUTO_TEST_CASE(a_style_desc_gives_the_looks_it_names_and_round_trips)
{
	const auto tag = put("styled.prefab.desc", R"({"__type":"prefab_desc","__version":5,"children":[
		{"__id":"00000000000000d2","name":"n","components":{"style":{"__type":"ui_style_desc",
			"hovered":{"color":[1,0,0,1]},"pressed":{"texture":"res://textures/pressed.txm.desc","uv_rect":[0,0,0.5,1]},"disabled":{}}}}]})");
	entt::registry world;
	scn::assemble_prefab(*assembler, world, world.create(), *load<scn::prefab_desc>(tag), "ui", tag);
	const auto styles = world.view<scn::ui_style>();
	BOOST_REQUIRE_EQUAL(styles.size(), 1u);
	const scn::ui_style& style = world.get<scn::ui_style>(styles.front());
	scn::ui_style expected;
	expected.hovered = scn::ui_state_look{ .color = glm::vec4{ 1.f, 0.f, 0.f, 1.f }, .texture = {}, .uv_rect = {} };
	expected.pressed = scn::ui_state_look{ .color = {}, .texture = res::tag{ "res://textures/pressed.txm.desc" }, .uv_rect = glm::vec4{ 0.f, 0.f, 0.5f, 1.f } };
	expected.disabled = scn::ui_state_look{};
	BOOST_TEST((style == expected));

	const auto written = load<scn::ui_style_desc>(put("style.desc", R"({"__type":"ui_style_desc","hovered":{"color":[1,0,0,1]}})"));
	boost::json::object out;
	written->serialize(out);
	scn::ui_style_desc back;
	back.deserialize(*descs, out);
	BOOST_TEST((back.hovered == expected.hovered));
	BOOST_TEST(!back.pressed);
	BOOST_TEST(!back.disabled);
}

// #1636: a scroll container with two others inside it: "row" and "inner" hang out of "list", "gone" is wholly outside.
BOOST_AUTO_TEST_CASE(a_clip_cuts_what_is_under_it_and_not_the_container)
{
	load_level(level_with(clip_tree()));
	viewport().size = { 1000, 1000 };
	frames(1);
	BOOST_TEST(!reg().all_of<scn::ui_clip_rect>(node("list")));
	BOOST_TEST(!reg().all_of<scn::ui_clip_rect>(node("beside")));
	BOOST_TEST((clip("row") == scn::ui_clip_rect{ { 100.f, 200.f }, { 500.f, 600.f } }));
	BOOST_TEST((clip("inner") == scn::ui_clip_rect{ { 100.f, 200.f }, { 500.f, 600.f } }));
	BOOST_TEST((clip("cell") == scn::ui_clip_rect{ { 300.f, 200.f }, { 500.f, 400.f } }));
	// "gone" is below its container: nothing of what is in it shows.
	BOOST_TEST(clip("lost").empty());
	BOOST_TEST(clip("lost").max.y == clip("lost").min.y);

	const std::uint64_t seen = generation();
	frames(3);
	BOOST_TEST(generation() == seen);

	// The rects stay as they are: only what is shown of them is cut.
	check_px("row", { 100.f, 500.f }, { 500.f, 700.f });
}

BOOST_AUTO_TEST_CASE(a_clip_follows_its_container_and_goes_with_it)
{
	load_level(level_with(clip_tree()));
	viewport().size = { 1000, 1000 };
	frames(1);
	std::uint64_t seen = generation();

	reg().get<scn::ui_anchor>(node("list")).offset_max.y = 550.f;
	frames(1);
	BOOST_TEST((clip("row") == scn::ui_clip_rect{ { 100.f, 200.f }, { 500.f, 550.f } }));
	BOOST_TEST(generation() > seen);

	seen = generation();
	reg().remove<scn::ui_clip>(node("list"));
	frames(1);
	BOOST_TEST(!reg().all_of<scn::ui_clip_rect>(node("row")));
	BOOST_TEST((clip("cell") == scn::ui_clip_rect{ { 300.f, 100.f }, { 700.f, 400.f } }));
	BOOST_TEST(generation() > seen);

	reg().remove<scn::ui_root>(node("layout"));
	frames(1);
	BOOST_TEST(reg().view<scn::ui_clip_rect>().empty());
}

BOOST_AUTO_TEST_CASE(a_clip_on_the_root_and_on_a_node_without_an_anchor)
{
	load_level(level_with(std::format(R"({},{{"name":"layout","components":{{"root":{{"__type":"ui_root_desc","size":[100,100]}},
		"clip":{{"__type":"ui_clip_desc"}}}},"children":[{{"name":"panel","components":{{{}}},"children":[
			{{"name":"plain","components":{{"clip":{{"__type":"ui_clip_desc"}}}},"children":[{{"name":"leaf","components":{{{}}}}}]}}]}}]}})",
		k_camera, anchor("[0,0]", "[0,0]", "[50,50]", "[150,80]"), anchor("[0,0]", "[1,1]", "[-20,-20]", "[20,20]"))));
	viewport().size = { 100, 100 };
	frames(1);
	BOOST_TEST((clip("panel") == scn::ui_clip_rect{ { 0.f, 0.f }, { 100.f, 100.f } }));
	BOOST_TEST((clip("leaf") == scn::ui_clip_rect{ { 50.f, 50.f }, { 100.f, 80.f } }));
}

BOOST_AUTO_TEST_CASE(a_node_without_an_anchor_is_cut_too)
{
	load_level(level_with(clip_tree()));
	viewport().size = { 1000, 1000 };
	reg().remove<scn::ui_anchor>(node("row"));
	frames(1);
	BOOST_TEST(!reg().all_of<scn::ui_rect>(node("row")));
	BOOST_TEST((clip("row") == scn::ui_clip_rect{ { 100.f, 200.f }, { 500.f, 600.f } }));
}

BOOST_AUTO_TEST_CASE(a_clip_alone_is_a_change)
{
	load_level(level_with(clip_tree()));
	viewport().size = { 1000, 1000 };
	reg().remove<scn::ui_clip>(node("list"));
	reg().remove<scn::ui_clip>(node("gone"));
	frames(1);
	// "lost" gets a clip and "cell" loses one: as many as before, and no rect moves.
	reg().remove<scn::ui_clip>(node("inner"));
	reg().emplace<scn::ui_clip>(node("gone"));
	const std::uint64_t seen = generation();
	frames(1);
	BOOST_TEST(generation() == seen + 1);
	BOOST_TEST(!reg().all_of<scn::ui_clip_rect>(node("cell")));
	BOOST_TEST(reg().all_of<scn::ui_clip_rect>(node("lost")));
	frames(2);
	BOOST_TEST(generation() == seen + 1);
}

BOOST_AUTO_TEST_CASE(a_node_moved_to_another_container_takes_its_clip)
{
	load_level(level_with(clip_tree()));
	viewport().size = { 1000, 1000 };
	frames(1);
	const entt::entity cell = node("cell");
	const entt::entity list = node("list");
	std::erase(reg().get<scn::children_component>(node("inner")).children, cell);
	reg().get<scn::children_component>(list).children.push_back(cell);
	reg().get<scn::parent_component>(cell).parent = list;
	frames(1);
	BOOST_TEST((clip("cell") == scn::ui_clip_rect{ { 100.f, 200.f }, { 500.f, 600.f } }));

	const entt::entity root = node("layout");
	std::erase(reg().get<scn::children_component>(list).children, cell);
	reg().get<scn::children_component>(root).children.push_back(cell);
	reg().get<scn::parent_component>(cell).parent = root;
	frames(1);
	BOOST_TEST(!reg().all_of<scn::ui_clip_rect>(cell));
}

#if SNK_TEST_COUNTS_HEAP
BOOST_AUTO_TEST_CASE(a_warm_layout_with_clips_takes_nothing_from_the_heap)
{
	sf.register_system<&count_begin>("test::count_begin", { .phase = ecs::phase::post_update, .before = { "scn::ui_layout" } });
	sf.register_system<&count_end>("test::count_end", { .phase = ecs::phase::post_update, .after = { "scn::ui_layout" } });
	std::string level_text = level_with(clip_tree());
	const std::string systems = R"("systems":["scn::ui_layout"])";
	const std::size_t at = level_text.find(systems);
	BOOST_REQUIRE(at != std::string::npos);
	level_text.replace(at, systems.size(), R"("systems":["test::count_begin","scn::ui_layout","test::count_end"])");
	load_level(level_text);
	viewport().size = { 1000, 1000 };
	reg().emplace<scn::ui_capture>(node("row"));
	reg().emplace<scn::ui_image>(node("cell"));
	reg().get_or_emplace<scn::local_transform>(node("cell")).local = glm::scale(glm::mat4{ 1.f }, glm::vec3{ 2.f });
	for (int i = 0; i < 6; ++i) {
		ds::frame_allocator_reset();
		frames(1);
	}
	BOOST_TEST(layout_runs == 6);
	BOOST_TEST(layout_allocations == 0u, layout_report);
}
#endif

BOOST_AUTO_TEST_CASE(a_capture_takes_only_the_part_a_clip_shows)
{
	load_level(level_with(clip_tree()));
	viewport().size = { 1000, 1000 };
	for (const std::string_view name : { "row", "gone" }) reg().emplace<scn::ui_capture>(node(name));
	frames(1);
	const auto& regions = reg().ctx().get<inp::input_capture>().regions;
	BOOST_REQUIRE_EQUAL(regions.size(), 1u);
	BOOST_TEST((regions[0] == glm::ivec4{ 100, 500, 499, 599 }));
}

BOOST_AUTO_TEST_CASE(a_clipped_capture_ends_at_the_scissors_pixels)
{
	load_level(level_with(clip_tree()));
	viewport().size = { 1500, 1500 };
	auto& list = reg().get<scn::ui_anchor>(node("list"));
	// In pixels the container is 151.65..750.15 by 300..900.3: the first and the last column and the last row are not drawn.
	list.offset_min.x = 101.1f;
	list.offset_max = { 500.1f, 600.2f };
	reg().emplace<scn::ui_capture>(node("row"));
	reg().emplace<scn::ui_capture>(node("list"));
	frames(1);
	const auto& regions = reg().ctx().get<inp::input_capture>().regions;
	BOOST_REQUIRE_EQUAL(regions.size(), 2u);
	// The container itself is not cut: its region holds every pixel it touches.
	BOOST_TEST((regions[0] == glm::ivec4{ 151, 300, 750, 900 }));
	BOOST_TEST((regions[1] == glm::ivec4{ 152, 750, 749, 899 }));
}

BOOST_AUTO_TEST_CASE(an_element_with_a_transform_of_its_own_is_a_problem)
{
	load_level(level_with(clip_tree()));
	viewport().size = { 1000, 1000 };
	const entt::entity row = node("row");
	for (const std::string_view name : { "layout", "row" }) reg().emplace<scn::ui_image>(node(name));
	reg().emplace<scn::text_component>(node("cell"));
	// The ui_root and the camera are not laid out: they stand where their transforms say.
	// "beside" draws nothing: what stands under it by its transform still does.
	const glm::mat4 moved = glm::translate(glm::mat4{ 1.f }, glm::vec3{ 5.f, 0.f, 0.f });
	reg().get_or_emplace<scn::local_transform>(node("layout")).local = moved;
	reg().get_or_emplace<scn::local_transform>(node("cam")).local = moved;
	reg().get_or_emplace<scn::local_transform>(node("beside")).local = moved;
	frames(1);
	BOOST_TEST((!problem_rows() || problem_rows()->empty()));

	reg().get_or_emplace<scn::local_transform>(row).local = moved;
	frames(1);
	BOOST_REQUIRE(problem_rows());
	BOOST_REQUIRE_EQUAL(problem_rows()->size(), 1u);
	BOOST_TEST(problem_rows()->front().find("UI element 'row'") != std::string::npos);

	reg().get<scn::local_transform>(row).local = glm::scale(glm::mat4{ 1.f }, glm::vec3{ 2.f });
	reg().get_or_emplace<scn::local_transform>(node("cell")).local = glm::rotate(glm::mat4{ 1.f }, 0.5f, glm::vec3{ 0.f, 0.f, 1.f });
	frames(1);
	BOOST_REQUIRE(problem_rows());
	BOOST_REQUIRE_EQUAL(problem_rows()->size(), 1u);
	BOOST_TEST(problem_rows()->front().find("UI element 'row'") != std::string::npos);
	BOOST_TEST(problem_rows()->front().find("and 1 more") != std::string::npos);
	const std::uint64_t seen = reg().ctx().get<scn::ui_layout_problems>().generation;
	frames(3);
	BOOST_TEST(reg().ctx().get<scn::ui_layout_problems>().generation == seen);

	reg().get<scn::local_transform>(row).local = glm::mat4{ 1.f };
	reg().get<scn::local_transform>(node("cell")).local = glm::mat4{ 1.f };
	frames(1);
	BOOST_TEST(problem_rows()->empty());
}

BOOST_AUTO_TEST_CASE(an_element_stands_y_up_in_its_world)
{
	const glm::mat4 matrix = scn::ui_element_matrix({ { 30.f, 40.f }, { 130.f, 90.f } });
	BOOST_TEST((matrix * glm::vec4{ 0.f, 0.f, 0.f, 1.f } == glm::vec4{ 30.f, -40.f, 0.f, 1.f }));
	BOOST_TEST((matrix * glm::vec4{ 100.f, -50.f, 0.f, 1.f } == glm::vec4{ 130.f, -90.f, 0.f, 1.f }));
}

BOOST_AUTO_TEST_CASE(image_and_clip_descs_spawn_their_components_and_round_trip)
{
	const auto tag = put("image.prefab.desc", R"({"__type":"prefab_desc","__version":5,"children":[
		{"__id":"00000000000000d2","name":"n","components":{
			"clip":{"__type":"ui_clip_desc"},
			"image":)" + std::string{ k_image } + "}}]}");
	entt::registry world;
	scn::assemble_prefab(*assembler, world, world.create(), *load<scn::prefab_desc>(tag), "ui", tag);
	const auto images = world.view<scn::ui_image>();
	BOOST_REQUIRE_EQUAL(images.size(), 1u);
	const entt::entity e = images.front();
	BOOST_TEST(world.all_of<scn::ui_clip>(e));
	BOOST_TEST(!world.all_of<scn::hidden_component>(e));

	// An edit of a field does not show a hidden node again.
	scn::set_visible(world, e, false);
	scn::assemble_ui_image(world, e, scn::ui_image_desc{}, "image");
	BOOST_TEST(world.all_of<scn::hidden_component>(e));
	scn::set_visible(world, e, true);
	BOOST_TEST(!world.all_of<scn::hidden_component>(e));
	scn::assemble_ui_image(world, e, *load<scn::ui_image_desc>(put("image.desc", k_image)), "image");
	const scn::ui_image expected{ .texture = res::tag{ "res://ui/panel.txm.desc" }, .uv_rect = { 0.5f, 0.f, 0.5f, 1.f },
		.color = { 1.f, 0.5f, 0.25f, 0.75f }, .border = { 1.f, 2.f, 3.f, 4.f }, .uv_border = { 0.1f, 0.2f, 0.3f, 0.4f },
		.premultiplied = true, .size = { 5.f, 6.f } };
	BOOST_TEST((world.get<scn::ui_image>(e) == expected));

	scn::ui_image_desc written;
	written.texture = expected.texture;
	written.uv_rect = expected.uv_rect;
	written.color = expected.color;
	written.border = expected.border;
	written.uv_border = expected.uv_border;
	written.premultiplied = expected.premultiplied;
	written.size = expected.size;
	boost::json::object out;
	written.serialize(out);
	scn::ui_image_desc back;
	back.deserialize(*descs, out);
	entt::registry again;
	const entt::entity copy = again.create();
	scn::assemble_ui_image(again, copy, back, "image");
	BOOST_TEST((again.get<scn::ui_image>(copy) == expected));

	scn::assemble_ui_image(again, copy, scn::ui_image_desc{}, "image");
	BOOST_TEST((again.get<scn::ui_image>(copy) == scn::ui_image{}));

	// A desc with no fields of its own.
	const auto clip = load<scn::ui_clip_desc>(put("clip.desc", R"({"__type":"ui_clip_desc"})"));
	boost::json::object clip_out;
	clip->serialize(clip_out);
	boost::json::object clip_default;
	const auto created = descs->create_instance(scn::ui_clip_desc::__type, res::tag{});
	BOOST_REQUIRE(created);
	created->serialize(clip_default);
	BOOST_TEST(boost::json::serialize(clip_out) == boost::json::serialize(clip_default));
	scn::ui_clip_desc clip_back;
	clip_back.deserialize(*descs, clip_out);
	boost::json::object clip_again;
	clip_back.serialize(clip_again);
	BOOST_TEST(boost::json::serialize(clip_again) == boost::json::serialize(clip_out));
}

BOOST_AUTO_TEST_SUITE_END()
