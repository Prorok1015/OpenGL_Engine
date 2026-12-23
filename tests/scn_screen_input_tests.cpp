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
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_scene_service_init.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/scene/ui/scn_ui_pointer.h>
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
		gs::route_input(router, mgr);
		mgr.find_set("level")->update(std::chrono::duration<float>(0.016f));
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
#endif

BOOST_AUTO_TEST_SUITE_END()
