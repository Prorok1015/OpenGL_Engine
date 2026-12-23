#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "heap_allocation_counter.hpp"
#include <snk/ecs/ecs_system.h>
#include <snk/game/gs_input_routing.h>
#include <snk/input/inp_ecs_input_manager.h>
#include <snk/input/inp_events.hpp>
#include <snk/input/inp_input_router.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_display_input.h>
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
#include <snk/scene/ui/scn_ui_state.h>
#include <chrono>
#include <memory_resource>
#include <string>
#include <utility>
#include <vector>

// #1634: input through world_display{screen}: the cursor of a shown world, its place in the input stack and the pointer
// events of its elements.

namespace {

using core::inp::KEY_ACTION;
using core::inp::MOUSE_BUTTONS;

struct heard
{
	std::vector<std::pair<entt::entity, scn::ui_pointer_kind>> events;
};

void hear_pointer(entt::registry& reg, const ecs::event_reader<scn::ui_pointer_event>& events)
{
	if (auto* out = reg.ctx().find<heard>()) {
		for (const auto& e : events.events()) out->events.emplace_back(e.payload.element, e.payload.kind);
	}
}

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
		auto& made = mgr.create_context("level", name, scn::context_kind::level, { "scn::ui_pointer", "test::hear" });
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

	std::shared_ptr<inp::ecs_input_manager> source;
	inp::input_router router;
	ecs::system_factory sf;
	std::shared_ptr<scn::hot_reload_manager> hot;
	scn::context_manager mgr;
};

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

// The layout writes its capture regions for the first camera of the world only.
BOOST_AUTO_TEST_CASE(ADisplayOfAnotherCameraOfTheLayout_GetsNoPointerAndSaysWhy)
{
	auto& made = world("book");
	camera(made, res::tag(res::tag::memory, "__page_rt"), { 0, 0, 160, 90 });
	auto& reg = made.state();
	const entt::entity root = reg.create();
	reg.emplace<scn::world_root_component>(root);
	const entt::entity first = camera(made, {}, { 0, 0, 160, 90 });
	reg.emplace<scn::parent_component>(first, root);
	reg.get_or_emplace<scn::children_component>(root).children.push_back(first);
	reg.emplace<scn::ui_root>(root, scn::ui_root{ .size = { 160.f, 90.f } });
	show("book");
	move_to({ 80.f, 45.f });
	frame();

	BOOST_TEST(!cursor("book"));
	const auto* problems = mgr.find("level", "room")->state().ctx().find<scn::display_input_problems>();
	BOOST_REQUIRE(problems);
	BOOST_TEST(!problems->rows.empty());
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

BOOST_AUTO_TEST_SUITE_END()
