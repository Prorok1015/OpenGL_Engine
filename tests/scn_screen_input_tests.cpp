#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "heap_allocation_counter.hpp"
#include "test_quad_geometry.hpp"
#include <snk/common/mem_allocator.h>
#include <snk/render/geom/rnd_geometry_desc.h>
#include <snk/scene/scn_geometry_holds.h>
#include <snk/ecs/ecs_system.h>
#include <snk/game/gs_input_replay.h>
#include <snk/game/gs_input_routing.h>
#include <snk/input/inp_ecs_input_manager.h>
#include <snk/input/inp_events.hpp>
#include <snk/input/inp_input_router.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_display_fit.h>
#include <snk/scene/level/scn_display_input.h>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/level/scn_input_displays.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/level/scn_world_display.h>
#include <snk/scene/level/scn_input_stack_desc.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_scene_service_init.h>
#include <snk/scene/ui/scn_ui_grid.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/scene/ui/scn_ui_pointer.h>
#include <snk/scene/ui/scn_ui_text_input.h>
#include <glm/gtc/matrix_transform.hpp>
#include <snk/scene/ui/scn_ui_state.h>
#include <chrono>
#include <memory_resource>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

// #1634: input through world_display{screen}: the cursor of a shown world, its place in the input stack and the pointer
// events of its elements.

namespace {

using core::inp::KEY_ACTION;
using core::inp::KEYBOARD_BUTTONS;
using core::inp::MOUSE_BUTTONS;

struct heard
{
	std::vector<std::pair<entt::entity, scn::ui_pointer_kind>> events;
	// The target of the last drag event.
	entt::entity target = entt::null;
};

void hear_pointer(entt::registry& reg, const ecs::event_reader<scn::ui_pointer_event>& events)
{
	if (auto* out = reg.ctx().find<heard>()) {
		for (const auto& e : events.events()) {
			out->events.emplace_back(e.payload.element, e.payload.kind);
			if (e.payload.kind >= scn::ui_pointer_kind::drag_start) out->target = e.payload.target;
		}
	}
}

#if SNK_TEST_COUNTS_HEAP
// Around "scn::ui_pointer" of a world that lists them.
std::optional<test_util::heap_allocation_counter> pointer_heap;
std::size_t pointer_allocations = 0;
std::string pointer_heap_report;

void count_pointer_begin(entt::registry&) { pointer_heap.emplace(); }

void count_pointer_end(entt::registry&)
{
	pointer_heap->stop();
	pointer_allocations += pointer_heap->count();
	if (pointer_heap->count() != 0) pointer_heap_report = test_util::heap_allocation_report();
	pointer_heap.reset();
}
#endif

struct screen_fixture : test_util::scene_env
{
	screen_fixture()
		: source(std::make_shared<inp::ecs_input_manager>())
		, router(source)
		, hot(std::make_shared<scn::hot_reload_manager>(*assembler, *rs))
		, mgr(*rs, *assembler, sf, hot)
	{
		scn::register_engine_event_types(mgr);
		scn::init_ui_pointer_system(sf);
		sf.register_system<&hear_pointer>("test::hear", { .phase = ecs::phase::post_update });
		auto& room = world("room");
		camera(room, {}, { 0, 0, 640, 360 });
	}

	scn::world_context& world(const char* name)
	{
		auto& made = mgr.create_context("level", name, scn::context_kind::level, systems);
		made.state().ctx().emplace<heard>();
		mgr.find_set("level")->set_mode(ecs::run_mode::play);
		return made;
	}

	static entt::entity camera(scn::world_context& in, const res::tag& target, glm::ivec4 viewport)
	{
		auto& reg = in.state();
		const entt::entity made = reg.create();
		auto& out = reg.emplace<scn::camera_component>(made);
		out.m_viewport = scn::viewport{ viewport };
		if (target.is_valid()) out.color_targets.push_back(target);
		return made;
	}

	// Another element with a ui_capture in a hud, over `region` of its camera; a later child is drawn over an earlier one.
	static entt::entity add_button(scn::world_context& in, glm::ivec4 region)
	{
		auto& reg = in.state();
		const entt::entity layout = reg.view<scn::ui_root>().front();
		const entt::entity made = reg.create();
		reg.emplace<scn::parent_component>(made, layout);
		reg.get_or_emplace<scn::children_component>(layout).children.push_back(made);
		reg.emplace<scn::ui_capture>(made);
		reg.emplace<scn::ui_rect>(made, scn::ui_rect{ { region.x, region.y }, { region.z, region.w } });
		reg.ctx().get<inp::input_capture>().regions.push_back(region);
		return made;
	}

	// A list of a hud over `region`, scrolled by up to `max`, with its capture region as the layout writes it.
	static entt::entity add_list(scn::world_context& in, entt::entity parent, glm::ivec4 region, float max)
	{
		auto& reg = in.state();
		const entt::entity made = reg.create();
		reg.emplace<scn::parent_component>(made, parent);
		reg.get_or_emplace<scn::children_component>(parent).children.push_back(made);
		reg.emplace<scn::ui_rect>(made, scn::ui_rect{ { region.x, region.y }, { region.z, region.w } });
		reg.emplace<scn::ui_scroll>(made, scn::ui_scroll{ 0.f, max });
		reg.ctx().get<inp::input_capture>().regions.push_back(region);
		return made;
	}

	// A scroll area of a hud over `region`, with `max` as the layout writes it.
	static entt::entity add_area(scn::world_context& in, entt::entity parent, glm::ivec4 region, glm::vec2 max)
	{
		const entt::entity made = add_list(in, parent, region, 0.f);
		in.state().remove<scn::ui_scroll>(made);
		in.state().emplace<scn::ui_scroll_area>(made, scn::ui_scroll_area{ .content = max, .max = max });
		return made;
	}

	static glm::vec2 area_offset(scn::world_context& in, entt::entity area) { return in.state().get<scn::ui_scroll_area>(area).offset; }

	static entt::entity layout_of(scn::world_context& in) { return in.state().view<scn::ui_root>().front(); }

	static void move_under(scn::world_context& in, entt::entity node, entt::entity parent)
	{
		auto& reg = in.state();
		std::erase(reg.get<scn::children_component>(reg.get<scn::parent_component>(node).parent).children, node);
		reg.replace<scn::parent_component>(node, parent);
		reg.get_or_emplace<scn::children_component>(parent).children.push_back(node);
	}

	static float offset_of(scn::world_context& in, entt::entity list) { return in.state().get<scn::ui_scroll>(list).offset; }

	void turn_wheel(float notches)
	{
		inp::input_event e;
		e.construct_payload<core::inp::scroll_move_event>(core::inp::scroll_move_event{ glm::vec2{ 0.f, notches } });
		source->on_handle_event(nullptr, e);
		frame();
	}

	// A frame in which no panel binds: the cursor is over nothing of the editor.
	void frame_unbound()
	{
		router.clear_bindings();
		step();
	}

	void step()
	{
		gs::route_input(router, mgr);
		mgr.find_set("level")->update(std::chrono::duration<float>(0.016f));
		// As the frame's post_update stage does.
		source->reset_frame_deltas();
	}

	// Events of `name` since the last call, as {element, kind}.
	std::vector<std::pair<entt::entity, int>> heard_in(const char* name)
	{
		auto& events = mgr.find("level", name)->state().ctx().get<heard>().events;
		std::vector<std::pair<entt::entity, int>> out;
		for (const auto& [element, what] : events) out.emplace_back(element, static_cast<int>(what));
		events.clear();
		return out;
	}

	static std::pair<entt::entity, int> said(entt::entity element, scn::ui_pointer_kind kind) { return { element, static_cast<int>(kind) }; }

	// A world of a 160 x 90 texture camera with one button over {30, 15} .. {60, 30} of a layout of the same size.
	scn::world_context& hud(const char* name, entt::entity* button = nullptr)
	{
		auto& made = world(name);
		auto& reg = made.state();
		const entt::entity root = reg.create();
		reg.emplace<scn::world_root_component>(root);
		const auto child = [&reg](entt::entity parent) {
			const entt::entity out = reg.create();
			reg.emplace<scn::parent_component>(out, parent);
			reg.get_or_emplace<scn::children_component>(parent).children.push_back(out);
			return out;
		};
		const entt::entity lens = camera(made, res::tag(res::tag::memory, std::string("__rt_") + name), { 0, 0, 160, 90 });
		reg.emplace<scn::parent_component>(lens, root);
		reg.get_or_emplace<scn::children_component>(root).children.push_back(lens);
		const entt::entity layout = child(root);
		reg.emplace<scn::ui_root>(layout, scn::ui_root{ .size = { 160.f, 90.f } });
		const entt::entity pressed = child(layout);
		reg.emplace<scn::ui_capture>(pressed);
		reg.emplace<scn::ui_rect>(pressed, scn::ui_rect{ { 30.f, 15.f }, { 60.f, 30.f } });
		reg.ctx().emplace<inp::input_capture>().regions.push_back({ 30, 15, 60, 30 });
		if (button) *button = pressed;
		return made;
	}

	// A display of `shown` over the top left quarter of the room's view.
	entt::entity show(const char* shown, int z = 0, bool input = true, bool modal = false)
	{
		auto& reg = mgr.find("level", "room")->state();
		const entt::entity made = reg.create();
		scn::world_display display;
		display.world = shown;
		display.output = scn::display_output::screen;
		display.z = z;
		display.anchors = scn::display_anchors{ { 0.f, 0.f }, { 0.5f, 0.5f } };
		reg.emplace<scn::world_display>(made, std::move(display));
		if (input) reg.emplace<scn::display_input>(made, scn::display_input{ scn::display_input_mode::pointer, modal });
		return made;
	}

	void move_to(glm::vec2 pos)
	{
		inp::input_event e;
		e.construct_payload<core::inp::cursor_move_event>(core::inp::cursor_move_event{ pos });
		source->on_handle_event(nullptr, e);
	}

	void left(KEY_ACTION action)
	{
		inp::input_event e;
		e.construct_payload<core::inp::mouse_click_event>(core::inp::mouse_click_event{ MOUSE_BUTTONS::LEFT, action });
		source->on_handle_event(nullptr, e);
	}

	void frame(bool game_view = true)
	{
		router.clear_bindings();
		if (game_view) router.bind_game_view({ "level", "room" }, { 0, 0, 640, 360 });
		else router.bind({ "level", "room" }, { 0, 0, 640, 360 });
		step();
	}

	const inp::input_state& input(const char* name) { return mgr.find("level", name)->state().ctx().get<inp::input_state>(); }
	bool clicks(const char* name) { return input(name).mouse[static_cast<std::size_t>(MOUSE_BUTTONS::LEFT)]; }
	const scn::display_cursor* cursor(const char* name) { return mgr.find("level", name)->state().ctx().find<scn::display_cursor>(); }

	void key(KEYBOARD_BUTTONS button, KEY_ACTION action)
	{
		inp::input_event e;
		e.construct_payload<core::inp::keyboard_event>(core::inp::keyboard_event{ button, action });
		source->on_handle_event(nullptr, e);
	}

	bool holds_key(const char* name, KEYBOARD_BUTTONS button) { return input(name).keyboard[static_cast<std::size_t>(button)]; }

	std::vector<std::string> systems{ "scn::ui_pointer", "test::hear" };
	std::shared_ptr<inp::ecs_input_manager> source;
	inp::input_router router;
	ecs::system_factory sf;
	std::shared_ptr<scn::hot_reload_manager> hot;
	scn::context_manager mgr;
};

}

namespace {

// How often the ui_state of a world gave a signal since the last call.
struct state_signals
{
	explicit state_signals(entt::registry& reg)
	{
		reg.on_construct<scn::ui_state>().connect<&state_signals::count>(*this);
		reg.on_update<scn::ui_state>().connect<&state_signals::count>(*this);
		reg.on_destroy<scn::ui_state>().connect<&state_signals::count>(*this);
	}
	void count(entt::registry&, entt::entity) { ++signals; }
	int taken() { return std::exchange(signals, 0); }

	int signals = 0;
};

bool has(const entt::registry& reg, entt::entity node, scn::ui_state_flag flag) { return scn::ui_states_of(reg, node).has(flag); }

}

BOOST_FIXTURE_TEST_SUITE(ScreenInputTests, screen_fixture)

BOOST_AUTO_TEST_CASE(AClickOnAButtonOfTheHud_DoesNotReachTheWorldBelow)
{
	hud("hud");
	show("hud");
	// (80, 45) of the window is (40, 22.5) of the hud's camera.
	move_to({ 80.f, 45.f });
	left(KEY_ACTION::DOWN);
	frame();

	BOOST_TEST(clicks("hud"));
	BOOST_TEST(!clicks("room"));
	BOOST_TEST(input("hud").mouse_pos == glm::vec2(40.f, 22.5f));
	BOOST_TEST(input("room").mouse_pos == glm::vec2(80.f, 45.f));
	BOOST_REQUIRE(cursor("hud"));
	BOOST_TEST(cursor("hud")->inside);
	BOOST_TEST(!cursor("room"));
}

// #1896
BOOST_AUTO_TEST_CASE(AClickWithinOneFrame_IsAPressAndThenAReleaseWithAClick)
{
	using kind = scn::ui_pointer_kind;
	entt::entity button = entt::null;
	hud("hud", &button);
	show("hud");
	move_to({ 80.f, 45.f });
	frame();
	heard_in("hud");

	left(KEY_ACTION::DOWN);
	left(KEY_ACTION::UP);
	frame();
	BOOST_TEST((heard_in("hud") == std::vector{ said(button, kind::press) }));
	frame();
	BOOST_TEST((heard_in("hud") == std::vector{ said(button, kind::release), said(button, kind::click) }));
}

BOOST_AUTO_TEST_CASE(AFlickWithinOneFrame_PressesWhereItStartedAndReleasesWhereItEnded)
{
	using kind = scn::ui_pointer_kind;
	entt::entity button = entt::null;
	hud("hud", &button);
	show("hud");
	move_to({ 80.f, 45.f });
	frame();
	heard_in("hud");

	left(KEY_ACTION::DOWN);
	move_to({ 300.f, 170.f });
	left(KEY_ACTION::UP);
	frame();
	BOOST_TEST((heard_in("hud") == std::vector{ said(button, kind::press) }));
	BOOST_TEST(input("hud").mouse_pos == glm::vec2(40.f, 22.5f));

	frame();
	const auto heard_now = heard_in("hud");
	BOOST_TEST((std::ranges::find(heard_now, said(button, kind::release)) != heard_now.end()));
	BOOST_TEST((std::ranges::find(heard_now, said(button, kind::click)) == heard_now.end()));
	BOOST_TEST(input("room").mouse_pos == glm::vec2(300.f, 170.f));
}

BOOST_AUTO_TEST_CASE(BesideTheButton_AndBesideTheDisplay_TheClickGoesOn)
{
	hud("hud");
	show("hud");
	move_to({ 300.f, 170.f });
	left(KEY_ACTION::DOWN);
	frame();
	BOOST_TEST(clicks("room"));
	BOOST_TEST(cursor("hud")->inside);
	left(KEY_ACTION::UP);
	frame();

	move_to({ 500.f, 300.f });
	left(KEY_ACTION::DOWN);
	frame();
	BOOST_TEST(clicks("room"));
	BOOST_TEST(!cursor("hud")->inside);
}

BOOST_AUTO_TEST_CASE(AHeldButton_KeepsTheCursorOfTheDisplayOutsideIt)
{
	hud("hud");
	show("hud");
	move_to({ 80.f, 45.f });
	left(KEY_ACTION::DOWN);
	frame();
	move_to({ 480.f, 270.f });
	frame();

	BOOST_TEST(clicks("hud"));
	BOOST_TEST(!clicks("room"));
	BOOST_TEST(input("hud").mouse_pos == glm::vec2(240.f, 135.f));
}

BOOST_AUTO_TEST_CASE(AModalDisplay_BlocksTheWorldBelowEverywhere)
{
	hud("menu");
	show("menu", 0, true, true);
	move_to({ 500.f, 300.f });
	left(KEY_ACTION::DOWN);
	frame();

	BOOST_TEST(!clicks("room"));
}

BOOST_AUTO_TEST_CASE(OfTwoDisplaysAtOnePoint_TheHigherZTakesTheClick)
{
	hud("low");
	hud("high");
	show("high", 2);
	show("low", 1);
	move_to({ 80.f, 45.f });
	left(KEY_ACTION::DOWN);
	frame();

	BOOST_TEST(clicks("high"));
	BOOST_TEST(!clicks("low"));
	BOOST_TEST(cursor("high")->inside);
	BOOST_TEST(!cursor("low")->inside);
}

// A display without display_input only shows, and only a game view routes through displays.
BOOST_AUTO_TEST_CASE(WithoutAnInputDisplayOrAGameView_RoutingIsAsBefore)
{
	hud("hud");
	const entt::entity display = show("hud", 0, false);
	move_to({ 80.f, 45.f });
	left(KEY_ACTION::DOWN);
	frame();
	BOOST_TEST(clicks("room"));
	BOOST_TEST(!clicks("hud"));
	BOOST_TEST(!cursor("hud"));
	left(KEY_ACTION::UP);
	frame();

	mgr.find("level", "room")->state().emplace<scn::display_input>(display);
	left(KEY_ACTION::DOWN);
	frame(false);
	BOOST_TEST(clicks("room"));
	BOOST_TEST(!clicks("hud"));
	BOOST_TEST(!cursor("hud"));
}

BOOST_AUTO_TEST_CASE(AButtonHearsTheCursorComeAndClick_AndNoClickWhenReleasedElsewhere)
{
	using kind = scn::ui_pointer_kind;
	entt::entity button = entt::null;
	auto& made = hud("hud", &button);
	show("hud");
	auto& events = made.state().ctx().get<heard>().events;
	const auto kinds = [&events, &button] {
		std::vector<int> out;
		for (const auto& [element, what] : events) {
			BOOST_TEST((element == button));
			out.push_back(static_cast<int>(what));
		}
		events.clear();
		return out;
	};
	const auto list = [](std::initializer_list<kind> what) {
		std::vector<int> out;
		for (const kind one : what) out.push_back(static_cast<int>(one));
		return out;
	};

	move_to({ 80.f, 45.f });
	frame();
	BOOST_TEST(kinds() == list({ kind::enter }), boost::test_tools::per_element());
	left(KEY_ACTION::DOWN);
	frame();
	left(KEY_ACTION::UP);
	frame();
	BOOST_TEST(kinds() == list({ kind::press, kind::release, kind::click }), boost::test_tools::per_element());

	left(KEY_ACTION::DOWN);
	frame();
	move_to({ 300.f, 170.f });
	frame();
	left(KEY_ACTION::UP);
	frame();
	BOOST_TEST(kinds() == list({ kind::press, kind::leave, kind::release }), boost::test_tools::per_element());

	// An element that goes between the press and the release says nothing more.
	move_to({ 80.f, 45.f });
	left(KEY_ACTION::DOWN);
	frame();
	events.clear();
	made.state().destroy(button);
	left(KEY_ACTION::UP);
	frame();
	BOOST_TEST(events.empty());
}

// The window goes to a monitor of 150 % while the button is held: the display grows under the cursor.
BOOST_AUTO_TEST_CASE(TheScaleOfTheMonitorChangedUnderAHeldButton_LosesNoClick)
{
	using kind = scn::ui_pointer_kind;
	entt::entity button = entt::null;
	hud("hud", &button);
	const entt::entity display = show("hud");
	auto& reg = mgr.find("level", "room")->state();
	// 320 x 180 pixels of the view of 360 at 100 %, 480 x 270 at 150 %.
	reg.get<scn::world_display>(display).anchors = scn::display_anchors{ .min = { 0.f, 0.f }, .max = { 0.f, 0.f },
		.offset_min = { 0.f, 0.f }, .offset_max = { 960.f, 540.f } };
	reg.emplace<scn::display_fit>(display, scn::display_fit{ scn::display_fit_mode::resize });

	move_to({ 100.f, 50.f });
	left(KEY_ACTION::DOWN);
	frame();
	(void)heard_in("hud");
	mgr.set_system_ui_scale(1.5f);
	frame();
	left(KEY_ACTION::UP);
	frame();
	const auto said_now = heard_in("hud");
	BOOST_REQUIRE_EQUAL(said_now.size(), 2u);
	BOOST_CHECK(said_now[0] == said(button, kind::release));
	BOOST_CHECK(said_now[1] == said(button, kind::click));

	// At 100 % this point is beside the button.
	move_to({ 160.f, 80.f });
	left(KEY_ACTION::DOWN);
	frame();
	BOOST_TEST(!heard_in("hud").empty());
}

BOOST_AUTO_TEST_CASE(AHeldButtonOverNothingAndBackOnAnotherElement_PressesAndClicksNothingThere)
{
	using kind = scn::ui_pointer_kind;
	entt::entity first = entt::null;
	auto& made = hud("hud", &first);
	const entt::entity second = add_button(made, { 100, 40, 130, 60 });
	show("hud");
	move_to({ 80.f, 45.f });
	frame();
	left(KEY_ACTION::DOWN);
	frame();
	heard_in("hud");

	move_to({ 900.f, 700.f });
	frame_unbound();
	BOOST_TEST(clicks("hud"));
	BOOST_TEST((heard_in("hud") == std::vector{ said(first, kind::leave) }));
	move_to({ 220.f, 100.f });
	frame();
	BOOST_TEST((heard_in("hud") == std::vector{ said(second, kind::enter) }));
	left(KEY_ACTION::UP);
	frame();
	BOOST_TEST((heard_in("hud") == std::vector{ said(first, kind::release) }));
	BOOST_TEST(!router.held_display("level"));
}

BOOST_AUTO_TEST_CASE(AHeldDisplayThatIsHiddenAndShownAgain_GivesNoPointerUntilTheNextPress)
{
	using kind = scn::ui_pointer_kind;
	entt::entity button = entt::null;
	hud("hud", &button);
	const entt::entity display = show("hud");
	auto& reg = mgr.find("level", "room")->state();
	move_to({ 80.f, 45.f });
	frame();
	left(KEY_ACTION::DOWN);
	frame();
	heard_in("hud");

	reg.emplace<scn::hidden_component>(display);
	frame();
	BOOST_TEST((heard_in("hud") == std::vector{ said(button, kind::leave), said(button, kind::release) }));
	reg.remove<scn::hidden_component>(display);
	frame();
	BOOST_TEST(!clicks("hud"));
	BOOST_TEST(!cursor("hud"));
	BOOST_TEST(heard_in("hud").empty());
	left(KEY_ACTION::UP);
	frame();
	BOOST_TEST((heard_in("hud") == std::vector{ said(button, kind::enter) }));
	left(KEY_ACTION::DOWN);
	frame();
	BOOST_TEST((heard_in("hud") == std::vector{ said(button, kind::press) }));
}

// A viewport counts from the bottom of the window.
BOOST_AUTO_TEST_CASE(TheDefaultTarget_FindsTheMainViewByItsViewportInTheWindow)
{
	hud("hud");
	show("hud");
	router.set_default_target(inp::input_target{ .set = "level" });
	move_to({ 80.f, 165.f });
	gs::route_input(router, mgr, nullptr, gs::display_routing{ .window_size = { 640, 480 } });

	BOOST_TEST(input("hud").mouse_pos == glm::vec2(40.f, 22.5f));
}

BOOST_AUTO_TEST_CASE(AViewImageMovedAndScaled_MapsToTheRectTheOverlayIsLaidAt)
{
	hud("hud");
	show("hud");
	BOOST_TEST((scn::display_rect({ { 0.f, 0.f }, { 0.5f, 0.5f } }, { 640, 360 }, 1.f) == glm::ivec4{ 0, 0, 320, 180 }));
	move_to({ 140.f, 72.5f });
	router.clear_bindings();
	router.bind_game_view({ "level", "room" }, { 100, 50, 420, 230 });
	step();

	BOOST_TEST(input("hud").mouse_pos == glm::vec2(40.f, 22.5f));
}

BOOST_AUTO_TEST_CASE(AnAuthoredRegionOfADescribedTarget_MapsTheCursorIntoTheViewport)
{
	auto& made = hud("hud");
	auto& shown = made.state().get<scn::camera_component>(made.state().view<scn::camera_component>().front());
	shown.color_targets[0] = res::tag::make("targets/hud.desc");
	shown.m_viewport = scn::viewport{ glm::ivec4{ 0, 0, 256, 256 } };
	const entt::entity display = show("hud");
	mgr.find("level", "room")->state().get<scn::world_display>(display).uv_rect = glm::vec4{ 0.25f, 0.f, 0.25f, 1.f };
	move_to({ 160.f, 90.f });
	router.clear_bindings();
	router.bind_game_view({ "level", "room" }, { 0, 0, 640, 360 });
	gs::route_input(router, mgr, nullptr,
		gs::display_routing{ .target_size = [](const res::tag&) { return std::optional{ glm::ivec2{ 512, 256 } }; } });

	BOOST_TEST(input("hud").mouse_pos == glm::vec2(192.f, 128.f));
}

BOOST_AUTO_TEST_CASE(AHiddenDisplayAndAWorldThatIsNotExtracted_GetNothing)
{
	auto& made = hud("hud");
	const entt::entity display = show("hud");
	auto& reg = mgr.find("level", "room")->state();
	move_to({ 80.f, 45.f });
	reg.emplace<scn::hidden_component>(display);
	frame();
	BOOST_TEST(!cursor("hud"));

	reg.remove<scn::hidden_component>(display);
	made.set_extract(false);
	left(KEY_ACTION::DOWN);
	frame();
	BOOST_TEST(!cursor("hud"));
	BOOST_TEST(clicks("room"));
}

BOOST_AUTO_TEST_CASE(AnOrderTheLevelGives_Wins)
{
	scn::input_stack_desc below;
	below.order = -5;
	hud("hud").set_input_stack(below);
	show("hud");
	mgr.find("level", "room")->state().ctx().emplace<inp::input_capture>().regions.push_back({ 0, 0, 640, 360 });
	move_to({ 80.f, 45.f });
	left(KEY_ACTION::DOWN);
	frame();

	BOOST_TEST(clicks("room"));
	BOOST_TEST(!clicks("hud"));
}

BOOST_AUTO_TEST_CASE(OfEqualZ_TheLaterOverlayIsOnTop_AndAModalOneWithoutAPointerStillBlocks)
{
	hud("low");
	hud("high");
	show("low");
	const entt::entity top = show("high");
	move_to({ 80.f, 45.f });
	left(KEY_ACTION::DOWN);
	frame();
	BOOST_TEST(clicks("high"));
	BOOST_TEST(!clicks("low"));
	left(KEY_ACTION::UP);
	frame();

	mgr.find("level", "room")->state().replace<scn::display_input>(top, scn::display_input{ scn::display_input_mode::none, true });
	move_to({ 500.f, 300.f });
	left(KEY_ACTION::DOWN);
	frame();
	BOOST_TEST(!clicks("room"));
	BOOST_TEST(!cursor("high"));
}

BOOST_AUTO_TEST_CASE(TheTopOfOverlappingElementsIsHeard_AndTheCursorLeavesOneForTheNext)
{
	using kind = scn::ui_pointer_kind;
	entt::entity under = entt::null;
	auto& made = hud("hud", &under);
	const entt::entity over = add_button(made, { 30, 15, 45, 30 });
	show("hud");
	move_to({ 70.f, 45.f });
	frame();
	BOOST_TEST((heard_in("hud") == std::vector{ said(over, kind::enter) }));
	move_to({ 100.f, 45.f });
	frame();
	BOOST_TEST((heard_in("hud") == std::vector{ said(over, kind::leave), said(under, kind::enter) }));
}

BOOST_AUTO_TEST_CASE(APressOnAGridElementThatTakesAnotherItem_IsDroppedWithoutAClick)
{
	using kind = scn::ui_pointer_kind;
	entt::entity row = entt::null;
	auto& made = hud("hud", &row);
	made.state().emplace<scn::ui_item>(row, scn::ui_item{ 3 });
	show("hud");
	move_to({ 80.f, 45.f });
	frame();
	left(KEY_ACTION::DOWN);
	frame();
	heard_in("hud");
	made.state().replace<scn::ui_item>(row, scn::ui_item{ 4 });
	frame();
	BOOST_TEST((heard_in("hud") == std::vector{ said(row, kind::release) }));
	left(KEY_ACTION::UP);
	frame();
	BOOST_TEST(heard_in("hud").empty());
}

BOOST_AUTO_TEST_CASE(APausedSetHearsNothing_AndAReleaseDuringThePauseArrivesAfterIt)
{
	using kind = scn::ui_pointer_kind;
	entt::entity button = entt::null;
	hud("hud", &button);
	show("hud");
	move_to({ 80.f, 45.f });
	frame();
	left(KEY_ACTION::DOWN);
	frame();
	heard_in("hud");

	mgr.find_set("level")->set_mode(ecs::run_mode::pause);
	left(KEY_ACTION::UP);
	frame();
	BOOST_TEST(heard_in("hud").empty());
	mgr.find_set("level")->set_mode(ecs::run_mode::play);
	frame();
	BOOST_TEST((heard_in("hud") == std::vector{ said(button, kind::release), said(button, kind::click) }));
}

// #1786
BOOST_AUTO_TEST_CASE(TheStatesOfAnElement_ComeAndGoWithItsEvents_AndGiveASignalOnlyWhenTheyChange)
{
	using flag = scn::ui_state_flag;
	entt::entity button = entt::null;
	auto& made = hud("hud", &button);
	auto& reg = made.state();
	const entt::entity label = reg.create();
	reg.emplace<scn::parent_component>(label, button);
	show("hud");
	state_signals signals(reg);
	move_to({ 300.f, 170.f });
	frame();
	BOOST_TEST(reg.view<scn::ui_state>().size() == 0u);

	move_to({ 80.f, 45.f });
	frame();
	BOOST_TEST(has(reg, button, flag::hovered));
	BOOST_TEST(!has(reg, button, flag::pressed));
	BOOST_TEST(has(reg, label, flag::hovered));
	BOOST_TEST(signals.taken() == 1);
	move_to({ 84.f, 47.f });
	frame();
	frame();
	BOOST_TEST(signals.taken() == 0);

	left(KEY_ACTION::DOWN);
	frame();
	BOOST_TEST(has(reg, button, flag::pressed));
	BOOST_TEST(signals.taken() == 1);
	// The press holds the pointer beside the button.
	move_to({ 300.f, 170.f });
	frame();
	BOOST_TEST(!has(reg, button, flag::hovered));
	BOOST_TEST(has(reg, button, flag::pressed));
	frame();
	BOOST_TEST(signals.taken() == 1);
	left(KEY_ACTION::UP);
	frame();
	BOOST_TEST(signals.taken() == 1);
	BOOST_TEST(reg.view<scn::ui_state>().size() == 0u);
}

// A button that was down before it came over the display presses nothing.
BOOST_AUTO_TEST_CASE(AHeldButtonThatComesOverAnElement_OnlyHoversIt_AndAHiddenDisplayTakesTheStatesAway)
{
	using flag = scn::ui_state_flag;
	entt::entity button = entt::null;
	auto& reg = hud("hud", &button).state();
	const entt::entity display = show("hud");
	move_to({ 500.f, 300.f });
	left(KEY_ACTION::DOWN);
	frame();
	move_to({ 80.f, 45.f });
	frame();
	BOOST_TEST(!has(reg, button, flag::pressed));
	left(KEY_ACTION::UP);
	frame();
	left(KEY_ACTION::DOWN);
	frame();
	BOOST_TEST(has(reg, button, flag::hovered));
	BOOST_TEST(has(reg, button, flag::pressed));

	mgr.find("level", "room")->state().destroy(display);
	frame();
	BOOST_TEST(reg.view<scn::ui_state>().size() == 0u);
}

BOOST_AUTO_TEST_CASE(ADisabledElement_StopsThePointerAndHearsNothing_AlsoUnderADisabledPanel)
{
	using flag = scn::ui_state_flag;
	entt::entity under = entt::null;
	auto& made = hud("hud", &under);
	auto& reg = made.state();
	const entt::entity button = add_button(made, { 30, 15, 60, 30 });
	show("hud");
	const auto check_deaf = [&] {
		move_to({ 80.f, 45.f });
		frame();
		left(KEY_ACTION::DOWN);
		frame();
		BOOST_TEST(clicks("hud"));
		BOOST_TEST(!clicks("room"));
		left(KEY_ACTION::UP);
		frame();
		BOOST_TEST(heard_in("hud").empty());
		BOOST_TEST(reg.view<scn::ui_state>().size() == 0u);
		BOOST_TEST(has(reg, button, flag::disabled));
		BOOST_TEST(!has(reg, under, flag::disabled));
	};
	reg.patch<scn::ui_capture>(button, [](scn::ui_capture& capture) { capture.disabled = true; });
	check_deaf();

	// The button itself is not disabled, a panel two levels above it is, as the elements of a grid in a scroll container.
	reg.patch<scn::ui_capture>(button, [](scn::ui_capture& capture) { capture.disabled = false; });
	const entt::entity layout = reg.view<scn::ui_root>().front();
	const entt::entity panel = reg.create();
	const entt::entity content = reg.create();
	reg.emplace<scn::ui_capture>(panel).disabled = true;
	reg.emplace<scn::parent_component>(panel, layout);
	reg.emplace<scn::parent_component>(content, panel);
	reg.emplace<scn::children_component>(panel).children.push_back(content);
	reg.emplace<scn::children_component>(content).children.push_back(button);
	reg.replace<scn::parent_component>(button, content);
	std::erase(reg.get<scn::children_component>(layout).children, button);
	reg.get<scn::children_component>(layout).children.push_back(panel);
	check_deaf();

	reg.patch<scn::ui_capture>(panel, [](scn::ui_capture& capture) { capture.disabled = false; });
	frame();
	BOOST_TEST(has(reg, button, flag::hovered));
}

BOOST_AUTO_TEST_CASE(AnElementDisabledOrHiddenUnderAPress_IsReleasedWithoutAClick)
{
	using kind = scn::ui_pointer_kind;
	entt::entity button = entt::null;
	auto& reg = hud("hud", &button).state();
	show("hud");
	for (const bool hide : { false, true }) {
		BOOST_TEST_INFO_SCOPE("hidden: " << hide);
		move_to({ 80.f, 45.f });
		frame();
		left(KEY_ACTION::DOWN);
		frame();
		heard_in("hud");
		if (hide) reg.emplace<scn::hidden_component>(button);
		else reg.patch<scn::ui_capture>(button, [](scn::ui_capture& capture) { capture.disabled = true; });
		frame();
		BOOST_TEST((heard_in("hud") == std::vector{ said(button, kind::leave), said(button, kind::release) }));
		BOOST_TEST(reg.view<scn::ui_state>().size() == 0u);
		left(KEY_ACTION::UP);
		frame();
		BOOST_TEST(heard_in("hud").empty());
		reg.remove<scn::hidden_component>(button);
		reg.patch<scn::ui_capture>(button, [](scn::ui_capture& capture) { capture.disabled = false; });
		move_to({ 300.f, 170.f });
		frame();
		heard_in("hud");
	}
}

BOOST_AUTO_TEST_CASE(AGridElementThatTakesAnotherItemUnderAPress_IsHoveredAndNotPressed)
{
	using flag = scn::ui_state_flag;
	entt::entity row = entt::null;
	auto& reg = hud("hud", &row).state();
	reg.emplace<scn::ui_item>(row, scn::ui_item{ 3 });
	show("hud");
	move_to({ 80.f, 45.f });
	left(KEY_ACTION::DOWN);
	frame();
	BOOST_TEST(has(reg, row, flag::pressed));
	reg.replace<scn::ui_item>(row, scn::ui_item{ 4 });
	frame();
	BOOST_TEST(has(reg, row, flag::hovered));
	BOOST_TEST(!has(reg, row, flag::pressed));
}

// The layout writes its capture regions for its first camera; a display of another one goes through UI units.
BOOST_AUTO_TEST_CASE(OfTwoCamerasOfALayout_TheStackAndTheEventsFindTheSameElement)
{
	using kind = scn::ui_pointer_kind;
	auto& made = world("book");
	// Shows the top left quarter of the layout; made first, so it is the one the display takes.
	const entt::entity page = camera(made, res::tag(res::tag::memory, "__page_rt"), { 0, 0, 160, 90 });
	auto& reg = made.state();
	reg.get<scn::camera_component>(page).projection = scn::camera_projection::ortho;
	reg.emplace<scn::camera_pipeline>(page).rect = scn::ortho_rect{ 0.f, 80.f, 0.f, 45.f };
	const entt::entity root = reg.create();
	reg.emplace<scn::world_root_component>(root);
	const entt::entity first = camera(made, res::tag(res::tag::memory, "__cover_rt"), { 0, 0, 160, 90 });
	reg.emplace<scn::parent_component>(first, root);
	reg.get_or_emplace<scn::children_component>(root).children.push_back(first);
	reg.emplace<scn::ui_root>(root, scn::ui_root{ .size = { 160.f, 90.f } });
	reg.ctx().emplace<inp::input_capture>();
	const entt::entity button = add_button(made, { 30, 15, 60, 30 });
	show("book");
	// (80, 45) of the page's camera, (40, 22.5) of the layout.
	move_to({ 160.f, 90.f });
	left(KEY_ACTION::DOWN);
	frame();

	BOOST_TEST(clicks("book"));
	BOOST_TEST(!clicks("room"));
	BOOST_TEST(input("book").mouse_pos == glm::vec2(80.f, 45.f));
	BOOST_TEST((heard_in("book") == std::vector{ said(button, kind::enter), said(button, kind::press) }));
}

#if SNK_TEST_COUNTS_HEAP
BOOST_AUTO_TEST_CASE(CollectingTheDisplaysOfAWarmFrame_AllocatesNothing)
{
	hud("hud");
	show("hud");
	auto& set = *mgr.find_set("level");
	std::pmr::vector<scn::input_display> out;
	out.reserve(4);
	const scn::target_size_fn none;
	scn::collect_input_displays(set, { 640, 360 }, none, out);
	BOOST_REQUIRE_EQUAL(out.size(), 1u);
	out.clear();

	test_util::heap_allocation_counter heap;
	scn::collect_input_displays(set, { 640, 360 }, none, out);
	heap.stop();
	BOOST_TEST(heap.count() == 0u, test_util::heap_allocation_report());
}

BOOST_AUTO_TEST_CASE(TheStatesOfANode_AreFoundWithoutAnAllocation)
{
	entt::entity button = entt::null;
	auto& reg = hud("hud", &button).state();
	show("hud");
	move_to({ 80.f, 45.f });
	frame();
	test_util::heap_allocation_counter heap;
	const scn::ui_state found = scn::ui_states_of(reg, button);
	heap.stop();
	BOOST_TEST(found.has(scn::ui_state_flag::hovered));
	BOOST_TEST(heap.count() == 0u, test_util::heap_allocation_report());
}
#endif

// The hud's camera is shown at two window pixels a UI unit.
BOOST_AUTO_TEST_CASE(TheWheelOverAList_ScrollsItToItsEnds_AndDoesNotReachTheWorldBelow)
{
	auto& made = hud("hud");
	const entt::entity list = add_list(made, layout_of(made), { 0, 0, 160, 90 }, 100.f);
	show("hud");
	move_to({ 80.f, 45.f });
	frame();

	turn_wheel(-1.f);
	BOOST_TEST(offset_of(made, list) == 80.f);
	BOOST_TEST(input("room").scroll.y == 0.f);
	turn_wheel(-1.f);
	BOOST_TEST(offset_of(made, list) == 100.f);
	turn_wheel(-1.f);
	BOOST_TEST(input("room").scroll.y == 0.f);
	turn_wheel(1.f);
	BOOST_TEST(offset_of(made, list) == 20.f);
}

BOOST_AUTO_TEST_CASE(AListAtItsEndGivesTheWheelToTheListAroundIt_AlsoFromADisabledElement)
{
	entt::entity button = entt::null;
	auto& made = hud("hud", &button);
	const entt::entity outer = add_list(made, layout_of(made), { 0, 0, 160, 90 }, 200.f);
	const entt::entity inner = add_list(made, outer, { 0, 0, 100, 60 }, 50.f);
	move_under(made, button, inner);
	made.state().get<scn::ui_capture>(button).disabled = true;
	show("hud");
	move_to({ 80.f, 45.f });
	frame();

	turn_wheel(-1.f);
	BOOST_TEST(offset_of(made, inner) == 50.f);
	BOOST_TEST(offset_of(made, outer) == 0.f);
	turn_wheel(-1.f);
	BOOST_TEST(offset_of(made, outer) == 80.f);
}

BOOST_AUTO_TEST_CASE(AnElementOverAList_KeepsTheWheelFromIt)
{
	auto& made = hud("hud");
	const entt::entity list = add_list(made, layout_of(made), { 0, 0, 160, 90 }, 100.f);
	add_button(made, { 0, 0, 160, 90 });
	show("hud");
	move_to({ 80.f, 45.f });
	frame();
	turn_wheel(-1.f);
	BOOST_TEST(offset_of(made, list) == 0.f);
}

BOOST_AUTO_TEST_CASE(ADragPastTheThresholdScrollsTheList_AndClicksNothing)
{
	using kind = scn::ui_pointer_kind;
	entt::entity button = entt::null;
	auto& made = hud("hud", &button);
	const entt::entity list = add_list(made, layout_of(made), { 0, 0, 160, 90 }, 100.f);
	move_under(made, button, list);
	show("hud");
	move_to({ 80.f, 45.f });
	frame();
	left(KEY_ACTION::DOWN);
	frame();
	heard_in("hud");

	// 10 UI units up.
	move_to({ 80.f, 25.f });
	frame();
	BOOST_TEST(offset_of(made, list) == 10.f, boost::test_tools::tolerance(1e-6f));
	// 10 units up is off the button.
	BOOST_TEST((heard_in("hud") == std::vector{ said(button, kind::leave), said(button, kind::release) }));
	// Beside the display the held pointer goes on.
	move_to({ 80.f, -55.f });
	frame();
	BOOST_TEST(offset_of(made, list) == 50.f);
	move_to({ 80.f, 45.f });
	frame();
	BOOST_TEST(offset_of(made, list) == 0.f);
	heard_in("hud");
	left(KEY_ACTION::UP);
	frame();
	BOOST_TEST(heard_in("hud").empty());
}

BOOST_AUTO_TEST_CASE(TheWheelOverAnArea_ScrollsItAlongY_AndWithShiftAlongX)
{
	auto& made = hud("hud");
	const entt::entity area = add_area(made, layout_of(made), { 0, 0, 160, 90 }, { 100.f, 100.f });
	show("hud");
	move_to({ 80.f, 45.f });
	frame();

	turn_wheel(-1.f);
	BOOST_TEST((area_offset(made, area) == glm::vec2{ 0.f, 80.f }));
	key(KEYBOARD_BUTTONS::LEFT_SHIFT, KEY_ACTION::DOWN);
	turn_wheel(-1.f);
	BOOST_TEST((area_offset(made, area) == glm::vec2{ 80.f, 80.f }));
	turn_wheel(-1.f);
	BOOST_TEST((area_offset(made, area) == glm::vec2{ 100.f, 80.f }));
}

BOOST_AUTO_TEST_CASE(ADragScrollsAnAreaBothWays_AndClicksNothing)
{
	using kind = scn::ui_pointer_kind;
	entt::entity button = entt::null;
	auto& made = hud("hud", &button);
	const entt::entity area = add_area(made, layout_of(made), { 0, 0, 160, 90 }, { 100.f, 100.f });
	move_under(made, button, area);
	show("hud");
	move_to({ 80.f, 45.f });
	frame();
	left(KEY_ACTION::DOWN);
	frame();
	heard_in("hud");

	// 20 UI units left, 10 up.
	move_to({ 40.f, 25.f });
	frame();
	BOOST_TEST(area_offset(made, area).x == 20.f, boost::test_tools::tolerance(1e-6f));
	BOOST_TEST(area_offset(made, area).y == 10.f, boost::test_tools::tolerance(1e-6f));
	left(KEY_ACTION::UP);
	frame();
	const auto heard = heard_in("hud");
	BOOST_TEST((std::ranges::find(heard, said(button, kind::click)) == heard.end()));
}

BOOST_AUTO_TEST_CASE(ShiftOverAPlainList_StillScrollsIt)
{
	auto& made = hud("hud");
	const entt::entity list = add_list(made, layout_of(made), { 0, 0, 160, 90 }, 100.f);
	show("hud");
	move_to({ 80.f, 45.f });
	frame();
	key(KEYBOARD_BUTTONS::LEFT_SHIFT, KEY_ACTION::DOWN);
	turn_wheel(-1.f);
	BOOST_TEST(offset_of(made, list) == 80.f);
}

BOOST_AUTO_TEST_CASE(AnAreaHiddenWhileItIsDragged_IsNotScrolledAnyMore)
{
	auto& made = hud("hud");
	const entt::entity area = add_area(made, layout_of(made), { 0, 0, 160, 90 }, { 100.f, 100.f });
	show("hud");
	move_to({ 80.f, 45.f });
	frame();
	left(KEY_ACTION::DOWN);
	frame();
	move_to({ 80.f, 5.f });
	frame();
	const glm::vec2 scrolled = area_offset(made, area);
	BOOST_TEST(scrolled.y > 0.f);
	scn::set_visible(made.state(), area, false);
	move_to({ 80.f, -55.f });
	frame();
	BOOST_TEST((area_offset(made, area) == scrolled));
}

// Each axis on its own: the inner container takes what it can, the area around it the rest.
BOOST_AUTO_TEST_CASE(TheWheelGoesToTheInnerContainerUntilItsEnd_ThenToTheAreaAroundIt)
{
	auto& made = hud("hud");
	const entt::entity outer = add_area(made, layout_of(made), { 0, 0, 160, 90 }, { 100.f, 200.f });
	const entt::entity inner = add_list(made, outer, { 0, 0, 160, 90 }, 50.f);
	show("hud");
	move_to({ 80.f, 45.f });
	frame();

	turn_wheel(-1.f);
	BOOST_TEST(offset_of(made, inner) == 50.f);
	BOOST_TEST((area_offset(made, outer) == glm::vec2{ 0.f }));
	turn_wheel(-1.f);
	BOOST_TEST((area_offset(made, outer) == glm::vec2{ 0.f, 80.f }));
}

// The key that closes a text field is not the game's, however the field goes.
BOOST_AUTO_TEST_CASE(AKeyHeldWhenATextFieldCloses_ReachesNoWorldUntilItIsLetGo)
{
	for (const bool hidden : { false, true }) {
		entt::entity button = entt::null;
		auto& made = hud(hidden ? "hidden" : "erased", &button);
		auto& reg = made.state();
		reg.emplace<scn::ui_text_input>(button);
		reg.ctx().emplace<scn::ui_focus>(button);
		const entt::entity shown = show(hidden ? "hidden" : "erased");
		const char* name = hidden ? "hidden" : "erased";
		move_to({ 80.f, 45.f });
		frame();

		key(KEYBOARD_BUTTONS::ENTER, KEY_ACTION::DOWN);
		frame();
		BOOST_TEST(!holds_key(name, KEYBOARD_BUTTONS::ENTER));
		if (hidden) scn::set_visible(reg, button, false);
		else reg.ctx().erase<scn::ui_focus>();
		frame();
		frame();
		BOOST_TEST(!holds_key(name, KEYBOARD_BUTTONS::ENTER));
		key(KEYBOARD_BUTTONS::ENTER, KEY_ACTION::UP);
		frame();
		key(KEYBOARD_BUTTONS::ENTER, KEY_ACTION::DOWN);
		frame();
		BOOST_TEST(holds_key(name, KEYBOARD_BUTTONS::ENTER));
		key(KEYBOARD_BUTTONS::ENTER, KEY_ACTION::UP);
		frame();
		mgr.find("level", "room")->state().destroy(shown);
	}
}

BOOST_AUTO_TEST_CASE(EscapeThatLeavesATextField_IsNotSeenByItsWorld_AndAModalWorldOverItTakesNoTextToIt)
{
	entt::entity button = entt::null;
	auto& low = hud("low", &button);
	low.state().emplace<scn::ui_text_input>(button);
	low.state().ctx().emplace<scn::ui_focus>(button);
	show("low");
	move_to({ 80.f, 45.f });
	frame();
	const auto type = [this] {
		inp::input_event e;
		e.construct_payload<core::inp::char_event>(core::inp::char_event{ U'a' });
		source->on_handle_event(nullptr, e);
		frame();
	};
	const auto heard = [&low] {
		const auto* input = low.state().ctx().find<inp::text_input>();
		return input && !input->events.empty();
	};
	type();
	BOOST_TEST(heard());

	key(KEYBOARD_BUTTONS::ESCAPE, KEY_ACTION::DOWN);
	frame();
	BOOST_TEST(!holds_key("low", KEYBOARD_BUTTONS::ESCAPE));
	key(KEYBOARD_BUTTONS::ESCAPE, KEY_ACTION::UP);
	frame();

	low.state().ctx().emplace<scn::ui_focus>(button);
	hud("top");
	show("top", 1, true, true);
	frame();
	type();
	BOOST_TEST(!heard());
}

BOOST_AUTO_TEST_CASE(AMoveWithinTheThreshold_IsStillAClick)
{
	using kind = scn::ui_pointer_kind;
	entt::entity button = entt::null;
	auto& made = hud("hud", &button);
	const entt::entity list = add_list(made, layout_of(made), { 0, 0, 160, 90 }, 100.f);
	move_under(made, button, list);
	show("hud");
	move_to({ 80.f, 45.f });
	frame();
	left(KEY_ACTION::DOWN);
	frame();
	heard_in("hud");

	// 5 UI units up.
	move_to({ 80.f, 35.f });
	frame();
	left(KEY_ACTION::UP);
	frame();
	BOOST_TEST(offset_of(made, list) == 0.f);
	BOOST_TEST((heard_in("hud") == std::vector{ said(button, kind::release), said(button, kind::click) }));
}

// The grid gives the element the press began on to another item, or puts it away, while the list is dragged.
BOOST_AUTO_TEST_CASE(ADragScrollGoesOn_WhenTheElementItBeganOnTakesAnotherItemOrIsPutAway)
{
	entt::entity button = entt::null;
	auto& made = hud("hud", &button);
	const entt::entity list = add_list(made, layout_of(made), { 0, 0, 160, 90 }, 100.f);
	move_under(made, button, list);
	made.state().emplace<scn::ui_item>(button, scn::ui_item{ 3 });
	show("hud");
	move_to({ 80.f, 45.f });
	frame();
	left(KEY_ACTION::DOWN);
	frame();
	move_to({ 80.f, 25.f });
	frame();
	heard_in("hud");

	made.state().replace<scn::ui_item>(button, scn::ui_item{ 40 });
	move_to({ 80.f, 5.f });
	frame();
	BOOST_TEST(offset_of(made, list) == 20.f);
	made.state().emplace<scn::hidden_component>(button);
	move_to({ 80.f, -15.f });
	frame();
	BOOST_TEST(offset_of(made, list) == 30.f);
	left(KEY_ACTION::UP);
	frame();
	BOOST_TEST(heard_in("hud").empty());
}

// Before the threshold the press is still the element's: it is dropped as any press of a row that takes another item
// (#1786), and the drag scrolls the list all the same.
BOOST_AUTO_TEST_CASE(APressDroppedByARecycledElement_CanStillDragTheList)
{
	using kind = scn::ui_pointer_kind;
	entt::entity button = entt::null;
	auto& made = hud("hud", &button);
	const entt::entity list = add_list(made, layout_of(made), { 0, 0, 160, 90 }, 100.f);
	move_under(made, button, list);
	made.state().emplace<scn::ui_item>(button, scn::ui_item{ 3 });
	show("hud");
	move_to({ 80.f, 45.f });
	frame();
	left(KEY_ACTION::DOWN);
	frame();
	heard_in("hud");
	made.state().replace<scn::ui_item>(button, scn::ui_item{ 40 });
	frame();
	BOOST_TEST((heard_in("hud") == std::vector{ said(button, kind::release) }));

	move_to({ 80.f, 25.f });
	frame();
	BOOST_TEST(offset_of(made, list) == 10.f, boost::test_tools::tolerance(1e-6f));
	left(KEY_ACTION::UP);
	frame();
	BOOST_TEST((heard_in("hud") == std::vector{ said(button, kind::leave) }));
}

// #1789: the hud's button at {30, 15, 60, 30} is dragged, a second one at {100, 50, 140, 80} is what it is dragged onto.
BOOST_AUTO_TEST_CASE(ADraggableElement_SaysStartMoveAndDropOnATarget_AndGivesNoClick)
{
	using kind = scn::ui_pointer_kind;
	entt::entity button = entt::null;
	auto& made = hud("hud", &button);
	made.state().get<scn::ui_capture>(button).draggable = true;
	const entt::entity slot = add_button(made, { 100, 50, 140, 80 });
	show("hud");
	move_to({ 80.f, 45.f });
	frame();
	left(KEY_ACTION::DOWN);
	frame();
	heard_in("hud");

	move_to({ 110.f, 45.f });
	frame();
	BOOST_TEST((heard_in("hud") == std::vector{ said(button, kind::leave), said(button, kind::drag_start) }));
	BOOST_CHECK(made.state().ctx().get<heard>().target == entt::entity{ entt::null });
	BOOST_TEST(made.state().get<scn::ui_state>(button).has(scn::ui_state_flag::pressed));

	move_to({ 240.f, 130.f });
	frame();
	BOOST_TEST((heard_in("hud") == std::vector{ said(slot, kind::enter), said(button, kind::drag_move) }));
	BOOST_CHECK(made.state().ctx().get<heard>().target == slot);
	BOOST_TEST(made.state().get<scn::ui_state>(slot).has(scn::ui_state_flag::hovered));

	left(KEY_ACTION::UP);
	frame();
	BOOST_TEST((heard_in("hud") == std::vector{ said(button, kind::drop), said(button, kind::release) }));
	BOOST_CHECK(made.state().ctx().get<heard>().target == slot);
	BOOST_TEST(!made.state().ctx().contains<scn::ui_drag>());
}

BOOST_AUTO_TEST_CASE(ADragIsCancelled_ByEscapeWhichNoWorldSees_AndByItsElementOrItsItemGoing)
{
	using kind = scn::ui_pointer_kind;
	entt::entity button = entt::null;
	auto& made = hud("hud", &button);
	auto& reg = made.state();
	reg.get<scn::ui_capture>(button).draggable = true;
	reg.emplace<scn::ui_item>(button, scn::ui_item{ 3 });
	show("hud");
	const auto start = [&] {
		move_to({ 80.f, 45.f });
		frame();
		left(KEY_ACTION::DOWN);
		frame();
		move_to({ 110.f, 45.f });
		frame();
		BOOST_REQUIRE(reg.ctx().contains<scn::ui_drag>());
		heard_in("hud");
	};
	// An element that still takes the pointer is under it again once it is not dragged.
	const auto cancelled = [&](bool entered) {
		auto expected = std::vector{ said(button, kind::drag_cancel), said(button, kind::release) };
		if (entered) expected.push_back(said(button, kind::enter));
		BOOST_TEST((heard_in("hud") == expected));
		BOOST_TEST(!reg.ctx().contains<scn::ui_drag>());
		left(KEY_ACTION::UP);
		frame();
		BOOST_TEST(heard_in("hud").empty());
	};

	start();
	key(KEYBOARD_BUTTONS::ESCAPE, KEY_ACTION::DOWN);
	frame();
	BOOST_TEST(!holds_key("room", KEYBOARD_BUTTONS::ESCAPE));
	BOOST_TEST(!holds_key("hud", KEYBOARD_BUTTONS::ESCAPE));
	cancelled(true);
	key(KEYBOARD_BUTTONS::ESCAPE, KEY_ACTION::UP);
	frame();

	start();
	reg.replace<scn::ui_item>(button, scn::ui_item{ 4 });
	frame();
	cancelled(true);

	start();
	reg.get<scn::ui_capture>(button).disabled = true;
	frame();
	cancelled(false);
	reg.get<scn::ui_capture>(button).disabled = false;

	start();
	reg.destroy(button);
	frame();
	cancelled(false);
}

BOOST_AUTO_TEST_CASE(InAList_ADraggableElementIsDragged_ADisabledOneIsNot_AndTheWheelStillScrolls)
{
	entt::entity button = entt::null;
	auto& made = hud("hud", &button);
	const entt::entity list = add_list(made, layout_of(made), { 0, 0, 160, 90 }, 100.f);
	move_under(made, button, list);
	made.state().get<scn::ui_capture>(button).draggable = true;
	show("hud");
	move_to({ 80.f, 45.f });
	frame();
	left(KEY_ACTION::DOWN);
	frame();
	move_to({ 80.f, 5.f });
	frame();
	BOOST_TEST(made.state().ctx().contains<scn::ui_drag>());
	BOOST_TEST(offset_of(made, list) == 0.f);
	left(KEY_ACTION::UP);
	frame();

	made.state().get<scn::ui_capture>(button).disabled = true;
	move_to({ 80.f, 45.f });
	frame();
	left(KEY_ACTION::DOWN);
	frame();
	move_to({ 80.f, 25.f });
	frame();
	BOOST_TEST(!made.state().ctx().contains<scn::ui_drag>());
	BOOST_TEST(offset_of(made, list) == 10.f, boost::test_tools::tolerance(1e-6f));
	left(KEY_ACTION::UP);
	frame();
	turn_wheel(-1.f);
	BOOST_TEST(offset_of(made, list) == 90.f);
}

BOOST_AUTO_TEST_CASE(ADragDoesNotOutliveEdit)
{
	using kind = scn::ui_pointer_kind;
	entt::entity button = entt::null;
	auto& made = hud("hud", &button);
	made.state().get<scn::ui_capture>(button).draggable = true;
	show("hud");
	move_to({ 80.f, 45.f });
	frame();
	left(KEY_ACTION::DOWN);
	frame();
	move_to({ 110.f, 45.f });
	frame();
	heard_in("hud");

	mgr.find_set("level")->set_mode(ecs::run_mode::edit);
	frame();
	BOOST_TEST(!made.state().ctx().contains<scn::ui_drag>());
	mgr.find_set("level")->set_mode(ecs::run_mode::play);
	frame();
	BOOST_TEST((heard_in("hud") == std::vector{ said(button, kind::drag_cancel), said(button, kind::release),
		said(button, kind::enter) }));
}

#if SNK_TEST_COUNTS_HEAP
BOOST_AUTO_TEST_CASE(HoverWheelAndDragOfAWarmFrame_AllocateNothingInThePointer)
{
	sf.register_system<&count_pointer_begin>("test::heap_begin", { .phase = ecs::phase::pre_update, .before = { "scn::ui_pointer" } });
	sf.register_system<&count_pointer_end>("test::heap_end", { .phase = ecs::phase::pre_update, .after = { "scn::ui_pointer" } });
	systems = { "test::heap_begin", "scn::ui_pointer", "test::heap_end", "test::hear" };
	entt::entity button = entt::null;
	auto& made = hud("hud", &button);
	const entt::entity list = add_list(made, layout_of(made), { 0, 0, 160, 90 }, 100.f);
	move_under(made, button, list);
	show("hud");
	const auto gesture = [&] {
		const auto next = [&](glm::vec2 at) {
			ds::frame_allocator_reset();
			move_to(at);
			frame();
			heard_in("hud");
		};
		next({ 80.f, 45.f });
		next({ 20.f, 45.f });
		next({ 80.f, 45.f });
		turn_wheel(-1.f);
		turn_wheel(1.f);
		left(KEY_ACTION::DOWN);
		next({ 80.f, 45.f });
		next({ 80.f, 5.f });
		next({ 80.f, 45.f });
		left(KEY_ACTION::UP);
		next({ 80.f, 45.f });
		made.state().get<scn::ui_capture>(button).draggable = true;
		left(KEY_ACTION::DOWN);
		next({ 80.f, 45.f });
		next({ 80.f, 5.f });
		next({ 80.f, 45.f });
		left(KEY_ACTION::UP);
		next({ 80.f, 45.f });
		made.state().get<scn::ui_capture>(button).draggable = false;
	};
	gesture();
	gesture();
	pointer_allocations = 0;
	gesture();
	BOOST_TEST(offset_of(made, list) == 0.f);
	BOOST_TEST(pointer_allocations == 0u, pointer_heap_report);
}
#endif

BOOST_AUTO_TEST_SUITE_END()

namespace {

// The room's camera looks down -Z at a 2 units high view, so a unit of the world is 180 pixels of the window; a 1 x 1
// monitor in the middle covers (230, 90) .. (410, 270).
struct monitor_fixture : screen_fixture
{
	monitor_fixture()
	{
		descs->register_desc<rnd::geometry_desc>("geometry_desc");
		auto& room = mgr.find("level", "room")->state();
		const entt::entity lens = room.view<scn::camera_component>().front();
		room.get<scn::camera_component>(lens).projection = scn::camera_projection::ortho;
		room.get<scn::camera_component>(lens).ortho_size = 2.f;
		room.emplace<scn::world_transform>(lens, scn::world_transform{ glm::translate(glm::mat4{ 1.f }, glm::vec3{ 0.f, 0.f, 10.f }) });
		const std::vector<float> corners{ -0.5f, -0.5f, 0.f, 0.f, 0.f, 0.5f, -0.5f, 0.f, 1.f, 0.f,
			0.5f, 0.5f, 0.f, 1.f, 1.f, -0.5f, 0.5f, 0.f, 0.f, 1.f };
		screen = require_loaded<rnd::geometry_desc>(put("screen.geom.desc",
			R"({"__type":"geometry_desc","layout":{"position":"vec3","uv":"vec2"},"indices":[0,1,2,0,2,3],"vertices":)"
			+ test_util::bytes_json(corners) + "}"));
		plain = require_loaded<rnd::geometry_desc>(put("plain.geom.desc", test_util::quad_geometry_json(0.5f)));
		scn::geometry_holds::attach(room, rs.get());
	}
	~monitor_fixture() { descs->unregister_desc("geometry_desc"); }

	entt::entity mesh(const res::res_handle<rnd::geometry_desc>& geometry, const glm::mat4& at)
	{
		auto& reg = mgr.find("level", "room")->state();
		const entt::entity made = reg.create();
		reg.emplace<scn::world_transform>(made, scn::world_transform{ at });
		reg.emplace<scn::renderable>(made);
		reg.emplace<scn::mesh_component>(made, scn::mesh_component{ scn::mesh_view{ 0, 4, 0, 6 } });
		reg.emplace<scn::geometry_component>(made, scn::geometry_component{ .geom_tag = geometry.get_tag() });
		return made;
	}

	entt::entity monitor(const char* shown, const glm::mat4& at = glm::mat4{ 1.f })
	{
		return monitor_of(screen, shown, at);
	}

	entt::entity monitor_of(const res::res_handle<rnd::geometry_desc>& geometry, const char* shown, const glm::mat4& at)
	{
		const entt::entity made = mesh(geometry, at);
		auto& reg = mgr.find("level", "room")->state();
		scn::world_display display;
		display.world = shown;
		reg.emplace<scn::world_display>(made, std::move(display));
		reg.emplace<scn::display_input>(made);
		return made;
	}

	// The middle of the hud's button, (45, 22.5) of its camera, on the monitor.
	static glm::vec2 on_button() { return { 280.625f, 135.f }; }

	void press_at(glm::vec2 at)
	{
		move_to(at);
		left(KEY_ACTION::DOWN);
		frame();
	}

	res::res_handle<rnd::geometry_desc> screen;
	res::res_handle<rnd::geometry_desc> plain;
};

}

BOOST_FIXTURE_TEST_SUITE(MonitorInputTests, monitor_fixture)

BOOST_AUTO_TEST_CASE(AClickOnAMonitor_GoesToItsWorldWhereTheRayMeetsIt)
{
	hud("hud");
	monitor("hud");
	press_at(on_button());

	BOOST_TEST(clicks("hud"));
	BOOST_TEST(!clicks("room"));
	BOOST_TEST(input("hud").mouse_pos.x == 45.f, boost::test_tools::tolerance(0.01f));
	BOOST_TEST(input("hud").mouse_pos.y == 22.5f, boost::test_tools::tolerance(0.01f));
}

BOOST_AUTO_TEST_CASE(AButtonOnAMonitor_HearsThePressTheReleaseAndTheClick)
{
	using kind = scn::ui_pointer_kind;
	entt::entity button = entt::null;
	hud("hud", &button);
	monitor("hud");
	move_to(on_button());
	frame();
	frame();
	heard_in("hud");

	left(KEY_ACTION::DOWN);
	frame();
	BOOST_TEST((heard_in("hud") == std::vector{ said(button, kind::press) }));
	left(KEY_ACTION::UP);
	frame();
	BOOST_TEST((heard_in("hud") == std::vector{ said(button, kind::release), said(button, kind::click) }));
}

BOOST_AUTO_TEST_CASE(AMeshInFront_AndTheBackOfAMonitor_TakeNoInputForIt)
{
	hud("hud");
	const entt::entity shown = monitor("hud");
	const entt::entity wall = mesh(screen, glm::translate(glm::mat4{ 1.f }, glm::vec3{ 0.f, 0.f, 1.f }));
	press_at(on_button());
	BOOST_TEST(clicks("room"));
	left(KEY_ACTION::UP);
	frame();

	auto& reg = mgr.find("level", "room")->state();
	reg.destroy(wall);
	reg.destroy(shown);
	monitor("hud", glm::rotate(glm::mat4{ 1.f }, glm::radians(180.f), glm::vec3{ 0.f, 1.f, 0.f }));
	press_at(on_button());
	BOOST_TEST(clicks("room"));
}

BOOST_AUTO_TEST_CASE(AMonitorWithoutUv_GivesNoInputAndSaysWhy)
{
	hud("hud");
	monitor_of(plain, "hud", glm::mat4{ 1.f });
	press_at(on_button());

	BOOST_TEST(clicks("room"));
	const auto* problems = mgr.find("level", "room")->state().ctx().find<scn::display_input_problems>();
	BOOST_REQUIRE(problems);
	BOOST_TEST(!problems->rows.empty());
}

BOOST_AUTO_TEST_CASE(AScreenDisplayOverTheMonitor_TakesTheClickFirst)
{
	hud("hud");
	hud("menu");
	monitor("hud");
	show("menu", 0, true, true);
	press_at(on_button());

	BOOST_TEST(clicks("menu"));
	BOOST_TEST(!clicks("hud"));
}

BOOST_AUTO_TEST_CASE(AHeldButtonGoesOnOverThePlaneOfItsTriangle_AndEndsWhenTheGeometryChanges)
{
	using kind = scn::ui_pointer_kind;
	entt::entity button = entt::null;
	hud("hud", &button);
	const entt::entity shown = monitor("hud");
	press_at(on_button());
	heard_in("hud");

	move_to({ 500.f, 135.f });
	frame();
	BOOST_TEST(clicks("hud"));
	BOOST_TEST(input("hud").mouse_pos.x == 240.f, boost::test_tools::tolerance(0.01f));
	heard_in("hud");

	move_to(on_button());
	frame();
	heard_in("hud");
	mgr.find("level", "room")->state().replace<scn::geometry_component>(shown, scn::geometry_component{ .geom_tag = plain.get_tag() });
	frame();
	BOOST_TEST((heard_in("hud") == std::vector{ said(button, kind::leave), said(button, kind::release) }));
}

BOOST_AUTO_TEST_CASE(TwoMonitorsShowingPartsOfOneAtlas_PointEachIntoItsOwnPart)
{
	using kind = scn::ui_pointer_kind;
	entt::entity left_button = entt::null;
	auto& made = hud("hud", &left_button);
	const entt::entity right_button = add_button(made, { 105, 15, 135, 30 });
	auto& room = mgr.find("level", "room")->state();
	const auto part = [&](float x, float from) {
		const entt::entity shown = monitor("hud", glm::translate(glm::mat4{ 1.f }, glm::vec3{ x, 0.f, 0.f }));
		room.get<scn::world_display>(shown).uv_rect = glm::vec4{ from, 0.f, 0.5f, 1.f };
	};
	part(-0.6f, 0.f);
	part(0.6f, 0.5f);

	// uv (0.5625, 0.75) of the left monitor, the pixel (45, 22.5).
	press_at({ 223.25f, 135.f });
	BOOST_TEST(input("hud").mouse_pos.x == 45.f, boost::test_tools::tolerance(0.01f));
	BOOST_TEST((heard_in("hud") == std::vector{ said(left_button, kind::enter), said(left_button, kind::press) }));
	left(KEY_ACTION::UP);
	frame();
	heard_in("hud");

	// The same place of the right one is the pixel (125, 22.5).
	press_at({ 439.25f, 135.f });
	BOOST_TEST(input("hud").mouse_pos.x == 125.f, boost::test_tools::tolerance(0.01f));
	BOOST_TEST((heard_in("hud")
		== std::vector{ said(left_button, kind::leave), said(right_button, kind::enter), said(right_button, kind::press) }));
}

BOOST_AUTO_TEST_CASE(AHeldButtonOverAPlaneSeenAlmostEdgeOn_KeepsTheLastPoint)
{
	hud("hud");
	const entt::entity shown = monitor("hud");
	press_at(on_button());

	auto& reg = mgr.find("level", "room")->state();
	reg.replace<scn::world_transform>(shown,
		scn::world_transform{ glm::rotate(glm::mat4{ 1.f }, glm::radians(89.99f), glm::vec3{ 0.f, 1.f, 0.f }) });
	move_to({ 400.f, 200.f });
	frame();

	BOOST_TEST(clicks("hud"));
	BOOST_TEST(input("hud").mouse_pos.x == 45.f, boost::test_tools::tolerance(0.01f));
	BOOST_TEST(input("hud").mouse_pos.y == 22.5f, boost::test_tools::tolerance(0.01f));
}

#if SNK_TEST_COUNTS_HEAP
BOOST_AUTO_TEST_CASE(TheRayAtAMonitorOfAWarmFrame_AllocatesNothing)
{
	hud("hud");
	monitor("hud");
	move_to(on_button());
	frame();
	frame();
	auto& set = *mgr.find_set("level");
	std::pmr::vector<scn::input_display> displays;
	displays.reserve(4);
	const scn::target_size_fn none;
	const glm::ivec4 main_view{ 0, 0, 640, 360 };
	scn::collect_input_displays(set, { 640, 360 }, none, displays);
	const glm::vec2 point{ on_button().x, 360.f - on_button().y };
	BOOST_REQUIRE(scn::pick_surface(set, displays, point, main_view, none));

	test_util::heap_allocation_counter heap;
	const auto found = scn::pick_surface(set, displays, point, main_view, none);
	heap.stop();
	BOOST_TEST_REQUIRE(found.has_value());
	BOOST_TEST(heap.count() == 0u, test_util::heap_allocation_report());

	auto& holder = *found->display.holder;
	scn::hold_surface(*set.find(holder.get_name()), found->surface);
	test_util::heap_allocation_counter held;
	const auto followed = scn::follow_surface(set, displays, holder, found->display.entity, point, main_view, none);
	held.stop();
	BOOST_TEST(followed.has_value());
	BOOST_TEST(held.count() == 0u, test_util::heap_allocation_report());
}
#endif

BOOST_AUTO_TEST_CASE(AWorldShownOnTheScreenAndOnAMonitor_TakesTheCursorFromTheOneItIsOver)
{
	auto& made = hud("hud");
	// Under the pixel the monitor is pressed at: off every region the click would go on to the scene.
	add_button(made, { 120, 45, 150, 65 });
	monitor("hud");
	show("hud");
	// On the monitor, beside the screen display of the top left quarter.
	press_at({ 380.f, 200.f });
	BOOST_TEST(clicks("hud"));
	BOOST_TEST(!clicks("room"));
	BOOST_TEST(input("hud").mouse_pos.x == 133.33f, boost::test_tools::tolerance(0.01f));
	BOOST_TEST(input("hud").mouse_pos.y == 55.f, boost::test_tools::tolerance(0.01f));
	left(KEY_ACTION::UP);
	frame();

	// Over both: the screen display.
	press_at({ 280.f, 135.f });
	BOOST_TEST(input("hud").mouse_pos.x == 140.f, boost::test_tools::tolerance(0.01f));
}

BOOST_AUTO_TEST_CASE(AButtonHeldOnTheSceneOrAScreenDisplay_SendsNoRayAtTheMonitors)
{
	hud("hud");
	hud("menu");
	monitor("hud");
	for (const bool over_menu : { false, true }) {
		BOOST_TEST_INFO_SCOPE("pressed on the menu: " << over_menu);
		if (over_menu) show("menu");
		press_at(over_menu ? glm::vec2{ 80.f, 45.f } : glm::vec2{ 500.f, 300.f });
		move_to({ 380.f, 200.f });
		frame();
		BOOST_TEST(!cursor("hud"));
		left(KEY_ACTION::UP);
		frame();
	}
}

BOOST_AUTO_TEST_CASE(TheCursorOnAMonitor_MovesByWhatItMovedSinceTheLastFrame)
{
	hud("hud");
	monitor("hud");
	move_to(on_button());
	frame();
	BOOST_TEST(input("hud").mouse_dir == glm::vec2(0.f));

	move_to({ 290.f, 135.f });
	frame();
	BOOST_TEST(input("hud").mouse_prev.x == 45.f, boost::test_tools::tolerance(0.01f));
	BOOST_TEST(input("hud").mouse_pos.x == 53.33f, boost::test_tools::tolerance(0.01f));
	BOOST_TEST(input("hud").mouse_dir.x < 0.f);
}

BOOST_AUTO_TEST_CASE(AWindowUiDrawnOverTheCameraThatSeesTheMonitor_TakesTheClick)
{
	hud("hud");
	monitor("hud");
	auto& over = world("overlay");
	const entt::entity lens = camera(over, {}, { 0, 0, 640, 360 });
	over.state().get<scn::camera_component>(lens).layer = 1;
	over.state().ctx().emplace<inp::input_capture>().regions.push_back({ 270, 125, 290, 145 });
	move_to(on_button());
	left(KEY_ACTION::DOWN);
	// Every world of the set is fed, as by the default target of a game.
	router.clear_bindings();
	router.bind_game_view({ "level", {} }, { 0, 0, 640, 360 });
	step();

	BOOST_TEST(clicks("overlay"));
	BOOST_TEST(!clicks("hud"));
}

BOOST_AUTO_TEST_CASE(ATurnedAndScaledMonitor_AndAPerspectiveCamera_PointWhereTheRayMeetsThem)
{
	hud("hud");
	const entt::entity shown = monitor("hud",
		glm::rotate(glm::mat4{ 1.f }, glm::radians(90.f), glm::vec3{ 0.f, 0.f, 1.f }) * glm::scale(glm::mat4{ 1.f }, glm::vec3{ 2.f }));
	move_to({ 320.f, 90.f });
	frame();
	BOOST_TEST(input("hud").mouse_pos.x == 120.f, boost::test_tools::tolerance(0.01f));
	BOOST_TEST(input("hud").mouse_pos.y == 45.f, boost::test_tools::tolerance(0.01f));

	auto& room = mgr.find("level", "room")->state();
	room.get<scn::camera_component>(room.view<scn::camera_component>().front()).projection = scn::camera_projection::perspective;
	room.replace<scn::world_transform>(shown, scn::world_transform{ glm::mat4{ 1.f } });
	move_to({ 320.f, 180.f });
	frame();
	BOOST_TEST(input("hud").mouse_pos.x == 80.f, boost::test_tools::tolerance(0.01f));
	BOOST_TEST(input("hud").mouse_pos.y == 45.f, boost::test_tools::tolerance(0.01f));
}

BOOST_AUTO_TEST_CASE(AMonitorSeenInASmallerGameView_PointsTheSame)
{
	hud("hud");
	monitor("hud");
	move_to({ 240.3125f, 117.5f });
	router.clear_bindings();
	router.bind_game_view({ "level", "room" }, { 100, 50, 420, 230 });
	step();

	BOOST_TEST(input("hud").mouse_pos.x == 45.f, boost::test_tools::tolerance(0.01f));
	BOOST_TEST(input("hud").mouse_pos.y == 22.5f, boost::test_tools::tolerance(0.01f));
}

BOOST_AUTO_TEST_CASE(AMonitorDestroyedUnderAHeldButton_GivesItsWorldARelease)
{
	using kind = scn::ui_pointer_kind;
	entt::entity button = entt::null;
	hud("hud", &button);
	const entt::entity shown = monitor("hud");
	press_at(on_button());
	heard_in("hud");

	mgr.find("level", "room")->state().destroy(shown);
	frame();
	BOOST_TEST((heard_in("hud") == std::vector{ said(button, kind::leave), said(button, kind::release) }));
}

BOOST_AUTO_TEST_CASE(AFocusedWorldSeenOnAMonitorOnly_KeepsTheKeyboardWhenTheCursorLeaves)
{
	entt::entity field = entt::null;
	auto& made = hud("hud", &field);
	made.state().replace<scn::ui_capture>(field, scn::ui_capture{ .focusable = true });
	monitor("hud");
	press_at(on_button());
	left(KEY_ACTION::UP);
	frame();
	move_to({ 500.f, 300.f });
	key(KEYBOARD_BUTTONS::W, KEY_ACTION::DOWN);
	frame();

	BOOST_TEST(holds_key("hud", KEYBOARD_BUTTONS::W));
	BOOST_TEST(!holds_key("room", KEYBOARD_BUTTONS::W));
}

// The monitor shows the hud's 160 x 90 over 180 x 180 window pixels around (320, 180).
BOOST_AUTO_TEST_CASE(ACapturedCursorPastTheViewIsStillLetGoByAModalWorld)
{
	auto& made = *mgr.find("level", "room");
	hud("menu");
	made.state().ctx().insert_or_assign(inp::cursor_request{ true });
	move_to({ 500.f, 300.f });
	frame();
	frame();
	BOOST_TEST(router.cursor_held());
	move_to({ 5000.f, 45.f });
	frame();
	show("menu", 0, true, true);
	frame();
	frame();
	BOOST_TEST(!router.cursor_held());
}

// #2248: the game asks, the routing decides, a person can always take the cursor back.
BOOST_AUTO_TEST_CASE(TheCursorAGameAsksFor_IsLetGoByEscapeAndPause_AndTakenAgainByAClickNoUiTakes)
{
	auto& made = *mgr.find("level", "room");
	entt::entity button = entt::null;
	hud("hud", &button);
	show("hud");
	// What a routing tells is taken by the next frame.
	const auto frames = [this] {
		frame();
		frame();
	};
	made.state().ctx().insert_or_assign(inp::cursor_request{ true });
	move_to({ 500.f, 300.f });
	frames();
	BOOST_TEST(router.cursor_held());
	// Captured, the cursor runs past the view and the game still hears the mouse.
	move_to({ 5000.f, 45.f });
	left(KEY_ACTION::DOWN);
	frame();
	BOOST_TEST(router.cursor_held());
	BOOST_TEST(clicks("room"));
	left(KEY_ACTION::UP);
	move_to({ 500.f, 300.f });
	frame();

	key(KEYBOARD_BUTTONS::ESCAPE, KEY_ACTION::DOWN);
	frame();
	BOOST_TEST(!router.cursor_held());
	key(KEYBOARD_BUTTONS::ESCAPE, KEY_ACTION::UP);
	frames();
	BOOST_TEST(!router.cursor_held());
	// Over the button of the HUD the click is the button's.
	move_to({ 80.f, 45.f });
	frames();
	left(KEY_ACTION::DOWN);
	frame();
	BOOST_TEST(!router.cursor_held());
	left(KEY_ACTION::UP);
	frame();
	// Beside it the click takes the cursor, and no world hears the button until it is up.
	move_to({ 500.f, 300.f });
	frames();
	left(KEY_ACTION::DOWN);
	frame();
	BOOST_TEST(router.cursor_held());
	BOOST_TEST(!clicks("room"));
	frame();
	BOOST_TEST(!clicks("room"));
	left(KEY_ACTION::UP);
	frame();

	mgr.find_set("level")->set_mode(ecs::run_mode::pause);
	frames();
	BOOST_TEST(!router.cursor_held());
	mgr.find_set("level")->set_mode(ecs::run_mode::play);
	frames();
	BOOST_TEST(router.cursor_held());
	source->on_focus_lost(nullptr);
	frame();
	BOOST_TEST(!router.cursor_held());

	// A menu opened and closed by Escape, the key still down when the game asks again.
	made.state().ctx().insert_or_assign(inp::cursor_request{ false });
	frames();
	key(KEYBOARD_BUTTONS::ESCAPE, KEY_ACTION::DOWN);
	frames();
	made.state().ctx().insert_or_assign(inp::cursor_request{ true });
	frames();
	BOOST_TEST(router.cursor_held());
}

BOOST_AUTO_TEST_CASE(TheWheelAndADragScrollAListOnAMonitor_AlsoBesideTheMesh)
{
	entt::entity button = entt::null;
	auto& made = hud("hud", &button);
	const entt::entity list = add_list(made, layout_of(made), { 0, 0, 160, 90 }, 100.f);
	move_under(made, button, list);
	monitor("hud");
	move_to(on_button());
	frame();

	turn_wheel(-1.f);
	BOOST_TEST(offset_of(made, list) == 80.f);
	BOOST_TEST(input("room").scroll.y == 0.f);
	turn_wheel(1.f);
	BOOST_TEST(offset_of(made, list) == 0.f);

	left(KEY_ACTION::DOWN);
	frame();
	// 10 UI units up.
	move_to(on_button() + glm::vec2{ 0.f, -20.f });
	frame();
	BOOST_TEST(offset_of(made, list) == 10.f, boost::test_tools::tolerance(0.01f));
	// Above the mesh the held pointer goes on over the plane of the monitor.
	move_to(on_button() + glm::vec2{ 0.f, -100.f });
	frame();
	BOOST_TEST(offset_of(made, list) == 50.f, boost::test_tools::tolerance(0.01f));
	left(KEY_ACTION::UP);
	frame();
}

BOOST_AUTO_TEST_CASE(AnAreaUnderAModalWorld_GetsNeitherTheWheelNorADrag)
{
	auto& made = hud("hud");
	const entt::entity area = add_area(made, layout_of(made), { 0, 0, 160, 90 }, { 100.f, 100.f });
	show("hud");
	hud("top");
	show("top", 1, true, true);
	move_to({ 80.f, 45.f });
	frame();
	turn_wheel(-1.f);
	left(KEY_ACTION::DOWN);
	frame();
	move_to({ 80.f, 5.f });
	frame();
	BOOST_TEST((area_offset(made, area) == glm::vec2{ 0.f }));
}

BOOST_AUTO_TEST_CASE(ARecordedDragOverAnArea_ScrollsItAgainInAReplay)
{
	const auto build = [](screen_fixture& game) {
		auto& made = game.hud("hud");
		const entt::entity area = add_area(made, layout_of(made), { 0, 0, 160, 90 }, { 100.f, 100.f });
		game.show("hud");
		return std::pair{ &made, area };
	};
	const auto taped = [](screen_fixture& game, gs::input_tape& tape) {
		game.router.clear_bindings();
		game.router.bind_game_view({ "level", "room" }, { 0, 0, 640, 360 });
		gs::tape_frame now{ std::chrono::duration<float>(0.016f), {}, { 640, 360 } };
		tape.begin_frame(now);
		gs::route_input(game.router, game.mgr);
		game.mgr.find_set("level")->update(now.dt);
		tape.end_frame();
		game.source->reset_frame_deltas();
	};

	std::string text;
	const auto [made, area] = build(*this);
	{
		gs::input_recorder tape(mgr, router, { .set = "level", .header = {}, .check_every = 1 },
			[&text](std::string_view lines) { text += lines; return std::string{}; });
		move_to({ 80.f, 45.f });
		taped(*this, tape);
		left(KEY_ACTION::DOWN);
		taped(*this, tape);
		move_to({ 40.f, 5.f });
		taped(*this, tape);
		left(KEY_ACTION::UP);
		taped(*this, tape);
		tape.finish("done");
	}
	const glm::vec2 recorded = area_offset(*made, area);
	BOOST_TEST(recorded.y > 0.f);

	screen_fixture again;
	const auto [replayed, same_area] = build(again);
	std::string error;
	auto recording = gs::recording::read(std::move(text), error);
	BOOST_REQUIRE_MESSAGE(recording, error);
	gs::input_replayer tape(again.mgr, again.router, std::move(recording), { .set = "level" });
	for (int i = 0; i < 100 && tape.report().status == gs::replay_status::running; ++i) taped(again, tape);
	BOOST_TEST((tape.report().status == gs::replay_status::matched), tape.report().message);
	BOOST_TEST((area_offset(*replayed, same_area) == recorded));
}

BOOST_AUTO_TEST_CASE(AnAreaInADraggablePanel_IsScrolledByADrag_AndTheWheelAndDragReachItOnAMonitor)
{
	entt::entity panel = entt::null;
	auto& made = hud("hud", &panel);
	made.state().get<scn::ui_capture>(panel).draggable = true;
	made.state().replace<scn::ui_rect>(panel, scn::ui_rect{ { 0.f, 0.f }, { 160.f, 90.f } });
	made.state().ctx().get<inp::input_capture>().regions.push_back({ 0, 0, 160, 90 });
	const entt::entity area = add_area(made, panel, { 0, 0, 160, 90 }, { 100.f, 100.f });
	monitor("hud");
	move_to(on_button());
	frame();
	turn_wheel(-1.f);
	BOOST_TEST((area_offset(made, area) == glm::vec2{ 0.f, 80.f }));
	turn_wheel(1.f);
	left(KEY_ACTION::DOWN);
	frame();
	move_to(on_button() + glm::vec2{ 0.f, -40.f });
	frame();
	BOOST_TEST(area_offset(made, area).y > 0.f);
	BOOST_TEST(!made.state().ctx().contains<scn::ui_drag>());
	left(KEY_ACTION::UP);
	frame();
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_FIXTURE_TEST_SUITE(UiFocusTests, screen_fixture)

namespace {
	void make_focusable(scn::world_context& in, entt::entity element)
	{
		in.state().replace<scn::ui_capture>(element, scn::ui_capture{ .keyboard = false, .focusable = true });
	}
}

BOOST_AUTO_TEST_CASE(APressOnAFocusableElement_GivesItsWorldTheKeyboard_AndEscapeTakesItBack)
{
	entt::entity field = entt::null;
	auto& made = hud("hud", &field);
	make_focusable(made, field);
	show("hud");
	move_to({ 80.f, 45.f });
	frame();
	left(KEY_ACTION::DOWN);
	frame();
	left(KEY_ACTION::UP);
	frame();
	const auto* focus = made.state().ctx().find<scn::ui_focus>();
	BOOST_REQUIRE(focus);
	BOOST_TEST((focus->element == field));

	key(KEYBOARD_BUTTONS::W, KEY_ACTION::DOWN);
	frame();
	BOOST_TEST(holds_key("hud", KEYBOARD_BUTTONS::W));
	BOOST_TEST(!holds_key("room", KEYBOARD_BUTTONS::W));

	key(KEYBOARD_BUTTONS::ESCAPE, KEY_ACTION::DOWN);
	frame();
	BOOST_TEST(holds_key("hud", KEYBOARD_BUTTONS::ESCAPE));
	BOOST_TEST(!holds_key("room", KEYBOARD_BUTTONS::ESCAPE));
	BOOST_TEST(!made.state().ctx().find<scn::ui_focus>());

	frame();
	BOOST_TEST(!holds_key("hud", KEYBOARD_BUTTONS::W));
	BOOST_TEST(!holds_key("room", KEYBOARD_BUTTONS::ESCAPE));
	key(KEYBOARD_BUTTONS::ESCAPE, KEY_ACTION::UP);
	frame();
	key(KEYBOARD_BUTTONS::ESCAPE, KEY_ACTION::DOWN);
	frame();
	BOOST_TEST(holds_key("room", KEYBOARD_BUTTONS::ESCAPE));
}

// #1786
BOOST_AUTO_TEST_CASE(TheFocusedState_FollowsTheFocus_WhoeverTakesItAway)
{
	using flag = scn::ui_state_flag;
	entt::entity field = entt::null;
	auto& made = hud("hud", &field);
	make_focusable(made, field);
	auto& reg = made.state();
	const entt::entity label = reg.create();
	reg.emplace<scn::parent_component>(label, field);
	show("hud");
	state_signals signals(reg);
	const auto press = [&](glm::vec2 at) {
		move_to(at);
		frame();
		left(KEY_ACTION::DOWN);
		frame();
		left(KEY_ACTION::UP);
		frame();
	};
	const auto focus = [&] {
		press({ 80.f, 45.f });
		// Beside the field, so the focus is all that is left.
		move_to({ 300.f, 170.f });
		frame();
		BOOST_TEST(has(reg, field, flag::focused));
		BOOST_TEST(has(reg, label, flag::focused));
		BOOST_TEST(!has(reg, field, flag::hovered));
		signals.taken();
		frame();
		BOOST_TEST(signals.taken() == 0);
	};
	const auto check_gone = [&] {
		BOOST_TEST(!has(reg, label, flag::focused));
		BOOST_TEST(reg.view<scn::ui_state>().size() == 0u);
		BOOST_TEST(signals.taken() == 1);
	};
	auto& set = *mgr.find_set("level");
	const auto escape = [&] {
		key(KEYBOARD_BUTTONS::ESCAPE, KEY_ACTION::DOWN);
		frame();
	};
	const auto let_escape_go = [&] {
		key(KEYBOARD_BUTTONS::ESCAPE, KEY_ACTION::UP);
		frame();
	};

	focus();
	escape();
	check_gone();
	let_escape_go();

	focus();
	press({ 300.f, 170.f });
	check_gone();

	// The game's code.
	focus();
	reg.ctx().erase<scn::ui_focus>();
	frame();
	check_gone();

	// A disabled element has no other state.
	focus();
	reg.patch<scn::ui_capture>(field, [](scn::ui_capture& capture) { capture.disabled = true; });
	BOOST_TEST(has(reg, field, flag::disabled));
	BOOST_TEST(!has(reg, field, flag::focused));
	frame();
	BOOST_TEST(reg.view<scn::ui_state>().size() == 0u);
	reg.patch<scn::ui_capture>(field, [](scn::ui_capture& capture) { capture.disabled = false; });

	// A Pause keeps the focus and runs no system of the world; Escape ends it there too.
	focus();
	set.set_mode(ecs::run_mode::pause);
	frame();
	BOOST_TEST(has(reg, field, flag::focused));
	BOOST_TEST(signals.taken() == 0);
	escape();
	check_gone();
	set.set_mode(ecs::run_mode::play);
	let_escape_go();

	focus();
	set.set_mode(ecs::run_mode::edit);
	frame();
	check_gone();
	set.set_mode(ecs::run_mode::play);

	focus();
	reg.destroy(field);
	BOOST_TEST(signals.taken() == 1);
	frame();
	BOOST_TEST(reg.view<scn::ui_state>().size() == 0u);
}

BOOST_AUTO_TEST_CASE(OnlyOneElementOfAWorldIsFocused_AndEditTakesTheOtherStatesToo)
{
	using flag = scn::ui_state_flag;
	entt::entity first = entt::null;
	auto& made = hud("hud", &first);
	const entt::entity second = add_button(made, { 70, 15, 100, 30 });
	make_focusable(made, first);
	make_focusable(made, second);
	auto& reg = made.state();
	show("hud");
	for (const auto& [at, focused, other] : { std::tuple{ glm::vec2{ 80.f, 45.f }, first, second }, std::tuple{ glm::vec2{ 160.f, 45.f }, second, first } }) {
		move_to(at);
		frame();
		left(KEY_ACTION::DOWN);
		frame();
		BOOST_TEST(has(reg, focused, flag::focused));
		BOOST_TEST(has(reg, focused, flag::pressed));
		BOOST_TEST(!has(reg, other, flag::focused));
		left(KEY_ACTION::UP);
		frame();
	}
	BOOST_TEST(has(reg, second, flag::hovered));
	mgr.find_set("level")->set_mode(ecs::run_mode::edit);
	frame();
	BOOST_TEST(reg.view<scn::ui_state>().size() == 0u);
}

BOOST_AUTO_TEST_CASE(TheFocusGoes_WithItsElementDestroyedOrNoLongerCapturing_AndWithItsWorld)
{
	for (const int gone : { 0, 1, 2 }) {
		BOOST_TEST_INFO_SCOPE("gone: " << gone);
		const std::string name = "hud" + std::to_string(gone);
		entt::entity field = entt::null;
		auto& made = hud(name.c_str(), &field);
		auto& reg = made.state();
		make_focusable(made, field);
		const entt::entity display = show(name.c_str());
		move_to({ 80.f, 45.f });
		frame();
		left(KEY_ACTION::DOWN);
		frame();
		left(KEY_ACTION::UP);
		frame();
		BOOST_REQUIRE(reg.ctx().contains<scn::ui_focus>());

		if (gone == 0) reg.destroy(field);
		if (gone == 1) reg.remove<scn::ui_capture>(field);
		if (gone == 2) mgr.destroy_context("level", name);
		frame();
		if (gone != 2) BOOST_TEST(!reg.ctx().contains<scn::ui_focus>());
		key(KEYBOARD_BUTTONS::W, KEY_ACTION::DOWN);
		frame();
		BOOST_TEST(holds_key("room", KEYBOARD_BUTTONS::W) == true);
		key(KEYBOARD_BUTTONS::W, KEY_ACTION::UP);
		mgr.find("level", "room")->state().destroy(display);
		frame();
	}
}

BOOST_AUTO_TEST_CASE(TheFocusMovesToAnotherWorld_AndEndsWhenPlayDoes)
{
	entt::entity first = entt::null;
	entt::entity second = entt::null;
	auto& hud_world = hud("hud", &first);
	auto& menu_world = hud("menu", &second);
	make_focusable(hud_world, first);
	make_focusable(menu_world, second);
	show("hud");
	auto& room = mgr.find("level", "room")->state();
	// The bottom right quarter.
	room.get<scn::world_display>(show("menu")).anchors = scn::display_anchors{ { 0.5f, 0.5f }, { 1.f, 1.f } };
	const auto click = [&](glm::vec2 at) {
		move_to(at);
		frame();
		left(KEY_ACTION::DOWN);
		frame();
		left(KEY_ACTION::UP);
		frame();
	};

	click({ 80.f, 45.f });
	BOOST_TEST(hud_world.state().ctx().contains<scn::ui_focus>());
	click({ 410.f, 225.f });
	BOOST_TEST(!hud_world.state().ctx().contains<scn::ui_focus>());
	BOOST_TEST(menu_world.state().ctx().contains<scn::ui_focus>());

	mgr.find_set("level")->set_mode(ecs::run_mode::pause);
	frame();
	BOOST_TEST(menu_world.state().ctx().contains<scn::ui_focus>());
	mgr.find_set("level")->set_mode(ecs::run_mode::edit);
	frame();
	BOOST_TEST(!menu_world.state().ctx().contains<scn::ui_focus>());
}

// The set that had the focus may be routed after this one.
BOOST_AUTO_TEST_CASE(EscapeThatEndsAFocusInOneSet_IsForNoWorldOfAnother)
{
	const auto made = [this](const char* name) -> scn::world_context& {
		return mgr.create_context("other", name, scn::context_kind::level, {});
	};
	mgr.create_set("other");
	auto& holder = made("holder");
	auto& menu = made("menu");
	mgr.find_set("other")->set_mode(ecs::run_mode::play);
	camera(menu, res::tag(res::tag::memory, "__other_rt"), { 0, 0, 160, 90 });
	auto& reg = holder.state();
	const entt::entity display = reg.create();
	scn::world_display shown;
	shown.world = "menu";
	shown.output = scn::display_output::screen;
	reg.emplace<scn::world_display>(display, std::move(shown));
	reg.emplace<scn::display_input>(display);
	menu.state().ctx().emplace<scn::ui_focus>(menu.state().create());

	key(KEYBOARD_BUTTONS::ESCAPE, KEY_ACTION::DOWN);
	frame();

	BOOST_TEST(!menu.state().ctx().contains<scn::ui_focus>());
	BOOST_TEST(menu.state().ctx().get<inp::input_state>().keyboard[static_cast<std::size_t>(KEYBOARD_BUTTONS::ESCAPE)]);
	BOOST_TEST(!holds_key("room", KEYBOARD_BUTTONS::ESCAPE));
}

BOOST_AUTO_TEST_CASE(ADisabledElement_GetsNoFocus_LosesItWhenAPanelAboveIsDisabled_AndTakesNoKeyboard)
{
	// The layout writes the capture, whose keyboard is asked here.
	scn::init_ui_layout_system(sf);
	systems = { "scn::ui_layout", "scn::ui_pointer", "test::hear" };
	entt::entity field = entt::null;
	auto& made = hud("hud", &field);
	auto& reg = made.state();
	reg.emplace<scn::ui_anchor>(field, scn::ui_anchor{ .offset_min = { 30.f, 15.f }, .offset_max = { 60.f, 30.f } });
	const entt::entity layout = reg.view<scn::ui_root>().front();
	const entt::entity panel = reg.create();
	reg.emplace<scn::ui_capture>(panel);
	reg.emplace<scn::parent_component>(panel, layout);
	reg.emplace<scn::children_component>(panel).children.push_back(field);
	reg.replace<scn::parent_component>(field, panel);
	std::erase(reg.get<scn::children_component>(layout).children, field);
	reg.get<scn::children_component>(layout).children.push_back(panel);
	reg.replace<scn::ui_capture>(field, scn::ui_capture{ .keyboard = true, .focusable = true });
	show("hud");
	const auto press = [&] {
		move_to({ 80.f, 45.f });
		frame();
		left(KEY_ACTION::DOWN);
		frame();
		left(KEY_ACTION::UP);
		frame();
	};
	const auto disable = [&](bool disabled) {
		reg.patch<scn::ui_capture>(panel, [&](scn::ui_capture& capture) { capture.disabled = disabled; });
		frame();
	};

	press();
	BOOST_TEST(reg.ctx().contains<scn::ui_focus>());
	BOOST_TEST(reg.ctx().get<inp::input_capture>().keyboard);

	disable(true);
	BOOST_TEST(!reg.ctx().contains<scn::ui_focus>());
	BOOST_TEST(!reg.ctx().get<inp::input_capture>().keyboard);
	press();
	BOOST_TEST(!reg.ctx().contains<scn::ui_focus>());

	disable(false);
	BOOST_TEST(!reg.ctx().contains<scn::ui_focus>());
	BOOST_TEST(reg.ctx().get<inp::input_capture>().keyboard);
}

BOOST_AUTO_TEST_CASE(TheFocusGoes_WithAPressElsewhere_ItsElement_ItsItemAndItsDisplay)
{
	entt::entity field = entt::null;
	auto& made = hud("hud", &field);
	make_focusable(made, field);
	const entt::entity display = show("hud");
	auto& reg = made.state();
	reg.emplace<scn::ui_item>(field, scn::ui_item{ 1 });
	const auto focus = [&] {
		move_to({ 80.f, 45.f });
		frame();
		left(KEY_ACTION::DOWN);
		frame();
		left(KEY_ACTION::UP);
		frame();
		BOOST_REQUIRE(reg.ctx().contains<scn::ui_focus>());
	};

	focus();
	move_to({ 500.f, 300.f });
	left(KEY_ACTION::DOWN);
	frame();
	left(KEY_ACTION::UP);
	frame();
	BOOST_TEST(!reg.ctx().contains<scn::ui_focus>());

	focus();
	reg.replace<scn::ui_item>(field, scn::ui_item{ 2 });
	frame();
	BOOST_TEST(!reg.ctx().contains<scn::ui_focus>());

	focus();
	reg.emplace<scn::hidden_component>(field);
	frame();
	BOOST_TEST(!reg.ctx().contains<scn::ui_focus>());
	reg.remove<scn::hidden_component>(field);

	focus();
	mgr.find("level", "room")->state().destroy(display);
	frame();
	BOOST_TEST(!reg.ctx().contains<scn::ui_focus>());
}

// #2267: a gamepad button held while the game did not get the gamepad gives no press.
BOOST_AUTO_TEST_CASE(APadButtonHeldWhileTheGamepadWasAway_GivesNoPressUntilItIsLetGo)
{
	systems = { "scn::ui_pointer", "test::hear", "inp::update_actions" };
	mgr.add_event<inp::action_event>();
	auto map = std::make_shared<inp::action_map>();
	map->add("Jump", { inp::GAMEPAD_BUTTONS::A });
	const std::shared_ptr<const inp::action_map> actions = map;

	entt::entity button = entt::null;
	auto& made = hud("hud", &button);
	auto& reg = made.state();
	reg.emplace<scn::ui_text_input>(button);
	show("hud");
	move_to({ 80.f, 45.f });

	bool host_types = false;
	router.set_host_typing([&host_types] { return host_types; });
	inp::gamepad_state pad;
	pad.connected = true;
	const auto frames = [&](bool down) {
		pad.buttons[static_cast<std::size_t>(inp::GAMEPAD_BUTTONS::A)] = down;
		bool pressed = false;
		for (int i = 0; i < 3; ++i) {
			source->set_gamepad(pad.connected ? pad : inp::gamepad_state{});
			router.clear_bindings();
			router.bind_game_view({ "level", "room" }, { 0, 0, 640, 360 });
			gs::route_input(router, mgr, actions);
			mgr.find_set("level")->update(std::chrono::duration<float>(0.016f));
			source->reset_frame_deltas();
			pressed = pressed || reg.ctx().get<inp::action_state>().pressed("Jump");
		}
		return pressed;
	};
	frames(false);
	BOOST_TEST(frames(true));
	frames(false);

	reg.ctx().emplace<scn::ui_focus>(button);
	BOOST_TEST(!frames(true));
	reg.ctx().erase<scn::ui_focus>();
	BOOST_TEST(!frames(true));
	frames(false);
	BOOST_TEST(frames(true));
	frames(false);

	host_types = true;
	BOOST_TEST(!frames(true));
	host_types = false;
	BOOST_TEST(!frames(true));
	frames(false);
	BOOST_TEST(frames(true));
	frames(false);

	pad.connected = false;
	BOOST_TEST(!frames(true));
	pad.connected = true;
	BOOST_TEST(!frames(true));
	frames(false);
	BOOST_TEST(frames(true));
	frames(false);

	const entt::entity menu = [this] {
		hud("menu");
		return show("menu", 1, true, true);
	}();
	BOOST_TEST(!frames(true));
	mgr.find("level", "room")->state().destroy(menu);
	BOOST_TEST(!frames(true));
	frames(false);
	BOOST_TEST(frames(true));
	router.set_host_typing({});
}

BOOST_AUTO_TEST_SUITE_END()
