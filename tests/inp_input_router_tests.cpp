#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include <snk/application/app_frame_stage.h>
#include <snk/application/app_loop_service.h>
#include <snk/application/application.h>
#include <snk/game/gs_engine_frame_stages.h>
#include <snk/game/gs_input_replay.h>
#include <snk/game/gs_input_routing.h>
#include <snk/input/inp_ecs_input_manager.h>
#include <snk/input/inp_events.hpp>
#include <snk/input/inp_input_router.h>
#include <snk/input/inp_input_system.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_world_context.h>
#include "edt_input_target.h"
#include "edt_scene_document.h"
#include <snk/editor/edt_editor_services.h>
#include <cmath>
#include <cstdint>
#include <memory>

// Input routing (#113): the raw state of ecs_input_manager, the bindings of inp::input_router and
// the state each context finds in its ctx. Headless: events are fed straight into the manager.

namespace {

using core::inp::KEY_ACTION;
using core::inp::KEYBOARD_BUTTONS;
using core::inp::MOUSE_BUTTONS;

constexpr auto idx(KEYBOARD_BUTTONS k) { return static_cast<std::size_t>(k); }
constexpr auto idx(MOUSE_BUTTONS b) { return static_cast<std::size_t>(b); }

// Left half and right half of a 400x200 window.
const glm::ivec4 LEFT_RECT{ 0, 0, 199, 200 };
const glm::ivec4 RIGHT_RECT{ 200, 0, 400, 200 };

// What a system running inside a context saw.
struct probe
{
	int runs = 0;
	bool focus = false;
	bool key_w = false;
	bool left_button = false;
};

void probe_input_system(const inp::input_state& state, const inp::input_focus& focus, probe& out)
{
	++out.runs;
	out.focus = focus.active;
	out.key_w = state.keyboard[idx(KEYBOARD_BUTTONS::W)];
	out.left_button = state.mouse[idx(MOUSE_BUTTONS::LEFT)];
}

struct router_fixture : test_util::scene_env
{
	router_fixture()
		: source(std::make_shared<inp::ecs_input_manager>())
		, router(source)
		, hot(std::make_shared<scn::hot_reload_manager>(*assembler, *rs))
		, mgr(*rs, *assembler, sf, hot)
	{
		sf.register_system<probe_input_system>("test::probe_input", { .phase = ecs::phase::pre_update, .run_in_edit = true });
	}

	void move_to(glm::vec2 pos)
	{
		inp::input_event e;
		e.construct_payload<core::inp::cursor_move_event>(core::inp::cursor_move_event{ pos });
		source->on_handle_event(nullptr, e);
	}

	void key(KEYBOARD_BUTTONS k, KEY_ACTION a)
	{
		inp::input_event e;
		e.construct_payload<core::inp::keyboard_event>(core::inp::keyboard_event{ k, a });
		source->on_handle_event(nullptr, e);
	}

	void click(MOUSE_BUTTONS b, KEY_ACTION a)
	{
		inp::input_event e;
		e.construct_payload<core::inp::mouse_click_event>(core::inp::mouse_click_event{ b, a });
		source->on_handle_event(nullptr, e);
	}

	// A frame of the game: the input is routed, then the frame ends as the post_update stage ends it.
	void route_frame()
	{
		gs::route_input(router, mgr);
		source->reset_frame_deltas();
	}

	scn::world_context& make(std::string_view set, std::string_view name, scn::context_kind kind = scn::context_kind::level)
	{
		if (!mgr.find_set(set)) mgr.create_set(set);
		auto& context = mgr.create_context(set, name, kind, { "test::probe_input" });
		context.state().ctx().emplace<probe>();
		return context;
	}

	// A UI context on top of the 3D one: takes the mouse inside `regions` (laid out in the previous frame).
	scn::world_context& make_ui(std::string_view name, int layer, std::vector<glm::ivec4> regions, bool keyboard = false)
	{
		auto& context = make("level", name);
		context.set_input_layer(layer);
		context.state().ctx().emplace<inp::input_capture>(inp::input_capture{ std::move(regions), keyboard });
		return context;
	}

	static bool left_of(scn::world_context& context) { return state_of(context).mouse[idx(MOUSE_BUTTONS::LEFT)]; }
	static bool w_of(scn::world_context& context) { return state_of(context).keyboard[idx(KEYBOARD_BUTTONS::W)]; }

	static const inp::input_state& state_of(scn::world_context& context) { return context.state().ctx().get<inp::input_state>(); }
	static bool focus_of(scn::world_context& context) { return context.state().ctx().get<inp::input_focus>().active; }

	std::shared_ptr<inp::ecs_input_manager> source;
	inp::input_router router;
	std::shared_ptr<scn::hot_reload_manager> hot;
	ecs::system_factory sf;
	scn::context_manager mgr;
};

}

BOOST_FIXTURE_TEST_SUITE(InpInputRouterTests, router_fixture)

// ---------------------------------------------------------------- router

BOOST_AUTO_TEST_CASE(Router_ContextUnderTheCursorGetsTheFullStateTheOtherGetsNeutral)
{
	router.bind({ "level", "a" }, LEFT_RECT);
	router.bind({ "level", "b" }, RIGHT_RECT);
	move_to({ 50, 50 });
	key(KEYBOARD_BUTTONS::W, KEY_ACTION::DOWN);
	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::DOWN);

	const auto a = router.route("level", "a");
	BOOST_TEST(a.focused);
	BOOST_TEST(a.state.keyboard[idx(KEYBOARD_BUTTONS::W)]);
	BOOST_TEST(a.state.mouse[idx(MOUSE_BUTTONS::LEFT)]);

	const auto b = router.route("level", "b");
	BOOST_TEST(!b.focused);
	BOOST_TEST(!b.state.keyboard[idx(KEYBOARD_BUTTONS::W)]);
	BOOST_TEST(!b.state.mouse[idx(MOUSE_BUTTONS::LEFT)]);
}

BOOST_AUTO_TEST_CASE(Router_NeutralStateKeepsTheLastCursorPositionAndNoDeltas)
{
	router.bind({ "level", "a" }, LEFT_RECT);
	move_to({ 100, 50 });
	move_to({ 110, 40 });
	inp::input_event scroll;
	scroll.construct_payload<core::inp::scroll_move_event>(core::inp::scroll_move_event{ glm::vec2{ 0, 3 } });
	source->on_handle_event(nullptr, scroll);

	const auto other = router.route("level", "other");
	BOOST_TEST(!other.focused);
	BOOST_TEST((other.state.mouse_pos == glm::vec2{ 110, 40 }));
	BOOST_TEST((other.state.mouse_prev == glm::vec2{ 110, 40 }));
	BOOST_TEST((other.state.mouse_dir == glm::vec2{ 0 }));
	BOOST_TEST((other.state.scroll == glm::vec2{ 0 }));

	const auto bound = router.route("level", "a");
	BOOST_TEST((bound.state.scroll == glm::vec2{ 0, 3 }));
}

BOOST_AUTO_TEST_CASE(Router_CursorStepIsNormalizedByTheSizeOfTheBinding)
{
	router.bind({ "level", "a" }, { 0, 0, 200, 100 });
	move_to({ 100, 50 });
	move_to({ 110, 40 });

	const auto routed = router.route("level", "a");
	BOOST_TEST((routed.state.mouse_prev == glm::vec2{ 100, 50 }));
	BOOST_TEST((routed.state.mouse_pos == glm::vec2{ 110, 40 }));
	// (prev - pos) / (size / 2) = (-10, 10) / (100, 50)
	BOOST_TEST(routed.state.mouse_dir.x == -0.1f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(routed.state.mouse_dir.y == 0.2f, boost::test_tools::tolerance(1e-5f));
}

BOOST_AUTO_TEST_CASE(Router_KeyboardAndDeltasAreIgnoredWhileTheCursorIsOutsideTheRect)
{
	router.bind({ "level", "a" }, { 100, 100, 200, 200 });
	move_to({ 10, 10 });
	key(KEYBOARD_BUTTONS::W, KEY_ACTION::DOWN);

	auto outside = router.route("level", "a");
	BOOST_TEST(!outside.focused);
	BOOST_TEST((outside.state.mouse_pos == glm::vec2{ 10, 10 })); // the cursor is still tracked
	BOOST_TEST(!outside.state.keyboard[idx(KEYBOARD_BUTTONS::W)]);
	BOOST_TEST((outside.state.mouse_dir == glm::vec2{ 0 }));

	move_to({ 150, 150 });
	auto inside = router.route("level", "a");
	BOOST_TEST(inside.focused);
	BOOST_TEST(inside.state.keyboard[idx(KEYBOARD_BUTTONS::W)]);
}

BOOST_AUTO_TEST_CASE(Router_ReleaseOutsideTheRectIsNotLost)
{
	router.bind({ "level", "a" }, { 100, 100, 200, 200 });
	move_to({ 150, 150 });
	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::DOWN);
	BOOST_TEST(router.route("level", "a").state.mouse[idx(MOUSE_BUTTONS::LEFT)]);
	source->reset_frame_deltas();

	move_to({ 5, 5 });                                  // a drag that left the rect...
	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::UP);         // ...and was released there
	source->reset_frame_deltas();
	move_to({ 150, 150 });
	BOOST_TEST(!router.route("level", "a").state.mouse[idx(MOUSE_BUTTONS::LEFT)]);
}

BOOST_AUTO_TEST_CASE(Router_FocusFollowsTheBindingUnderTheCursor)
{
	router.bind({ "level", "a" }, LEFT_RECT);
	router.bind({ "level", "b" }, RIGHT_RECT);

	move_to({ 50, 50 });
	BOOST_TEST(router.route("level", "a").focused);
	BOOST_TEST(!router.route("level", "b").focused);

	move_to({ 300, 50 });
	BOOST_TEST(!router.route("level", "a").focused);
	BOOST_TEST(router.route("level", "b").focused);

	move_to({ 300, 500 }); // below both
	BOOST_TEST(!router.route("level", "a").focused);
	BOOST_TEST(!router.route("level", "b").focused);
}

BOOST_AUTO_TEST_CASE(Router_OverlappingRectsTheLastBoundWins)
{
	router.bind({ "level", "under" }, { 0, 0, 300, 300 });
	router.bind({ "level", "over" }, { 100, 100, 200, 200 });
	key(KEYBOARD_BUTTONS::W, KEY_ACTION::DOWN);

	move_to({ 150, 150 }); // in both
	BOOST_TEST(router.route("level", "over").focused);
	BOOST_TEST(!router.route("level", "under").focused);

	move_to({ 20, 20 });   // only in the lower one
	BOOST_TEST(!router.route("level", "over").focused);
	BOOST_TEST(router.route("level", "under").focused);
}

BOOST_AUTO_TEST_CASE(Router_ASetBindingFeedsEveryContextOfTheSetOnly)
{
	router.bind({ "level", "" }, LEFT_RECT);
	move_to({ 50, 50 });

	BOOST_TEST(router.route("level", "a").focused);
	BOOST_TEST(router.route("level", "b").focused);
	BOOST_TEST(!router.route("play", "a").focused);
}

BOOST_AUTO_TEST_CASE(Router_DefaultTargetCoversTheWholeBackbufferWithoutNormalizedDelta)
{
	router.set_default_target(inp::input_target{ .set = "level" });
	move_to({ 100000, 100000 });
	move_to({ 100010, 100020 });

	const auto routed = router.route("level", "anything");
	BOOST_TEST(routed.focused);
	BOOST_TEST((routed.state.mouse_dir == glm::vec2{ 0 }));
	BOOST_TEST(std::isfinite(routed.state.mouse_dir.x));
	BOOST_TEST(!router.route("play", "anything").focused);
}

BOOST_AUTO_TEST_CASE(Router_ABindingUnderTheCursorBeatsTheDefaultTarget)
{
	router.set_default_target(inp::input_target{ .set = "level" });
	router.bind({ "preview", "pv" }, LEFT_RECT);

	move_to({ 50, 50 });
	BOOST_TEST(router.route("preview", "pv").focused);
	BOOST_TEST(!router.route("level", "main").focused);

	move_to({ 300, 50 }); // outside every binding: back to the default
	BOOST_TEST(!router.route("preview", "pv").focused);
	BOOST_TEST(router.route("level", "main").focused);
}

BOOST_AUTO_TEST_CASE(Router_ClearBindingsDropsThemButKeepsTheDefault)
{
	router.set_default_target(inp::input_target{ .set = "level" });
	router.bind({ "preview", "pv" }, LEFT_RECT);
	move_to({ 50, 50 });
	BOOST_REQUIRE(router.binding_count() == 1u);

	router.clear_bindings();
	BOOST_TEST(router.binding_count() == 0u);
	BOOST_TEST(!router.route("preview", "pv").focused);
	BOOST_TEST(router.route("level", "main").focused);
}

BOOST_AUTO_TEST_CASE(Router_NoBindingNoDefaultMeansNeutralEverywhere)
{
	move_to({ 50, 50 });
	key(KEYBOARD_BUTTONS::W, KEY_ACTION::DOWN);
	const auto routed = router.route("level", "main");
	BOOST_TEST(!routed.focused);
	BOOST_TEST(!routed.state.keyboard[idx(KEYBOARD_BUTTONS::W)]);
}

// ---------------------------------------------------------------- contexts

BOOST_AUTO_TEST_CASE(Contexts_ViewportInputOfThePrefabDoesNotReachTheMainContext)
{
	auto& main_ctx = make("level", "main");
	auto& preview = make("level", "__prefab_preview", scn::context_kind::preview);

	router.bind({ "level", "main" }, LEFT_RECT);
	router.bind({ "level", "__prefab_preview" }, RIGHT_RECT);
	move_to({ 300, 50 }); // over the prefab viewport
	key(KEYBOARD_BUTTONS::W, KEY_ACTION::DOWN);
	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::DOWN);

	route_frame();

	BOOST_TEST(focus_of(preview));
	BOOST_TEST(state_of(preview).keyboard[idx(KEYBOARD_BUTTONS::W)]);
	BOOST_TEST(state_of(preview).mouse[idx(MOUSE_BUTTONS::LEFT)]);
	BOOST_TEST(!focus_of(main_ctx));
	BOOST_TEST(!state_of(main_ctx).keyboard[idx(KEYBOARD_BUTTONS::W)]);
	BOOST_TEST(!state_of(main_ctx).mouse[idx(MOUSE_BUTTONS::LEFT)]);

	move_to({ 50, 50 }); // and back over the main viewport
	route_frame();
	BOOST_TEST(focus_of(main_ctx));
	BOOST_TEST(!focus_of(preview));
	BOOST_TEST(!state_of(preview).keyboard[idx(KEYBOARD_BUTTONS::W)]);
}

BOOST_AUTO_TEST_CASE(Contexts_ThePreviewSetIsIsolatedFromTheLevelAndItsBindingGoesWithIt)
{
	auto& main_ctx = make("level", "main");
	auto& preview = mgr.create_preview("p", "__prefab_preview", { "test::probe_input" });
	preview.state().ctx().emplace<probe>();
	const inp::input_target preview_target{ .set = scn::context_manager::preview_set_name("p"), .context = "__prefab_preview" };

	router.bind({ "level", "main" }, LEFT_RECT);
	router.bind(preview_target, RIGHT_RECT);
	move_to({ 300, 50 }); // over the preview
	key(KEYBOARD_BUTTONS::W, KEY_ACTION::DOWN);
	route_frame();
	mgr.update(std::chrono::duration<float>(0.01f));

	BOOST_TEST(focus_of(preview));
	BOOST_TEST(state_of(preview).keyboard[idx(KEYBOARD_BUTTONS::W)]);
	BOOST_TEST(!focus_of(main_ctx));
	BOOST_TEST(!state_of(main_ctx).keyboard[idx(KEYBOARD_BUTTONS::W)]);
	BOOST_TEST(preview.state().ctx().get<probe>().runs == 1); // it runs although the level set is not the one hovered
	BOOST_TEST(preview.state().ctx().get<probe>().key_w);
	BOOST_TEST(!main_ctx.state().ctx().get<probe>().key_w);

	// the preview is closed: the binding of this frame has nothing to feed, the level is not affected
	mgr.destroy_preview("p");
	router.clear_bindings();
	router.bind({ "level", "main" }, LEFT_RECT);
	router.bind(preview_target, RIGHT_RECT);
	route_frame();
	BOOST_TEST(!focus_of(main_ctx));
	BOOST_TEST(!state_of(main_ctx).keyboard[idx(KEYBOARD_BUTTONS::W)]);

	// reopened under the same tag: the same target is live again
	auto& reopened = mgr.create_preview("p", "__prefab_preview");
	route_frame();
	BOOST_TEST(focus_of(reopened));
	BOOST_TEST(state_of(reopened).keyboard[idx(KEYBOARD_BUTTONS::W)]);
	BOOST_TEST(!focus_of(main_ctx));
}

BOOST_AUTO_TEST_CASE(Contexts_ANonFocusedContextGetsNeutralState)
{
	auto& focused = make("level", "a");
	auto& other = make("level", "b");
	auto& elsewhere = make("preview:p", "pv", scn::context_kind::preview);
	router.bind({ "level", "a" }, LEFT_RECT);
	move_to({ 120, 80 });
	key(KEYBOARD_BUTTONS::W, KEY_ACTION::DOWN);

	route_frame();

	BOOST_TEST(focus_of(focused));
	BOOST_TEST(state_of(focused).keyboard[idx(KEYBOARD_BUTTONS::W)]);
	for (auto* context : { &other, &elsewhere }) {
		BOOST_TEST(!focus_of(*context));
		BOOST_TEST(!state_of(*context).keyboard[idx(KEYBOARD_BUTTONS::W)]);
		BOOST_TEST((state_of(*context).mouse_pos == glm::vec2{ 120, 80 }));
		BOOST_TEST((state_of(*context).mouse_dir == glm::vec2{ 0 }));
	}
}

BOOST_AUTO_TEST_CASE(Contexts_WithoutTheEditorEveryContextOfTheLevelSetGetsTheState)
{
	auto& a = make("level", "a");
	auto& b = make("level", "b");
	auto& play = make("play", "a", scn::context_kind::play);
	router.set_default_target(inp::input_target{ .set = "level" });
	move_to({ 700, 400 });
	key(KEYBOARD_BUTTONS::W, KEY_ACTION::DOWN);

	route_frame();

	for (auto* context : { &a, &b }) {
		BOOST_TEST(focus_of(*context));
		BOOST_TEST(state_of(*context).keyboard[idx(KEYBOARD_BUTTONS::W)]);
	}
	BOOST_TEST(!focus_of(play));
	BOOST_TEST(!state_of(play).keyboard[idx(KEYBOARD_BUTTONS::W)]);
}

BOOST_AUTO_TEST_CASE(Contexts_ThePlayTwinTakesTheInputFromTheLevelContextOfTheSameName)
{
	auto& level = make("level", "w");
	auto& play = make("play", "w", scn::context_kind::play);
	router.bind({ "play", "w" }, LEFT_RECT);
	move_to({ 10, 10 });
	key(KEYBOARD_BUTTONS::W, KEY_ACTION::DOWN);

	route_frame();

	BOOST_TEST(focus_of(play));
	BOOST_TEST(!focus_of(level));
}

// ---------------------------------------------------------------- input layers (#271)

// The UI button covers x 100..150, y 100..140 of the window; the 3D world is everywhere else.
const glm::ivec4 BUTTON{ 100, 100, 150, 140 };

BOOST_AUTO_TEST_CASE(Layers_AClickOverAUiRegionDoesNotReachThe3DWorldEvenInTheFirstFrame)
{
	auto& world = make("level", "3d");
	auto& ui = make_ui("ui", 1, { BUTTON });
	router.set_default_target(inp::input_target{ .set = "level" });
	move_to({ 120, 120 });
	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::DOWN);

	route_frame(); // the only frame: the layout is static, the click is brand new

	BOOST_TEST(left_of(ui));
	BOOST_TEST(focus_of(ui));
	BOOST_TEST(!left_of(world));
	BOOST_TEST(!focus_of(world));
	BOOST_TEST((state_of(world).mouse_pos == glm::vec2{ 120, 120 }));
}

BOOST_AUTO_TEST_CASE(Layers_OutsideTheRegionsBothWorldsGetTheFullStateAsBefore)
{
	auto& world = make("level", "3d");
	auto& ui = make_ui("ui", 1, { BUTTON });
	router.set_default_target(inp::input_target{ .set = "level" });
	move_to({ 300, 50 });
	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::DOWN);

	route_frame();

	for (auto* context : { &world, &ui }) {
		BOOST_TEST(left_of(*context));
		BOOST_TEST(focus_of(*context));
	}
}

BOOST_AUTO_TEST_CASE(Layers_WithoutLayersAndRegionsNothingChanges)
{
	auto& a = make("level", "a");
	auto& b = make("level", "b");
	router.set_default_target(inp::input_target{ .set = "level" });
	move_to({ 120, 120 });
	key(KEYBOARD_BUTTONS::W, KEY_ACTION::DOWN);
	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::DOWN);

	route_frame();

	for (auto* context : { &a, &b }) {
		BOOST_TEST(left_of(*context));
		BOOST_TEST(w_of(*context));
		BOOST_TEST(focus_of(*context));
	}
}

BOOST_AUTO_TEST_CASE(Layers_TheHigherLayerWinsWhereRegionsOverlap)
{
	auto& world = make("level", "3d");
	auto& low = make_ui("hud", 1, { { 0, 0, 200, 200 } });
	auto& top = make_ui("modal", 2, { BUTTON });
	router.set_default_target(inp::input_target{ .set = "level" });
	move_to({ 120, 120 }); // in both regions
	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::DOWN);
	route_frame();
	BOOST_TEST(left_of(top));
	BOOST_TEST(!left_of(low));
	BOOST_TEST(!left_of(world));

	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::UP);
	route_frame();
	move_to({ 20, 20 }); // only in the lower one
	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::DOWN);
	route_frame();
	BOOST_TEST(!left_of(top));
	BOOST_TEST(left_of(low));
	BOOST_TEST(!left_of(world));
}

BOOST_AUTO_TEST_CASE(Layers_ADragThatStartedOnTheUiNeverLeaksInto3D)
{
	auto& world = make("level", "3d");
	auto& ui = make_ui("ui", 1, { BUTTON });
	router.set_default_target(inp::input_target{ .set = "level" });
	move_to({ 120, 120 });
	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::DOWN);
	route_frame();
	BOOST_TEST(left_of(ui));

	move_to({ 300, 300 }); // dragged out of the button, button still held
	route_frame();
	BOOST_TEST(left_of(ui));
	BOOST_TEST(!left_of(world));
	BOOST_TEST(!focus_of(world));

	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::UP);
	route_frame();
	BOOST_TEST(!left_of(ui));
	BOOST_TEST(!focus_of(world)); // the release frame still belongs to the owner
	route_frame();
	BOOST_TEST(focus_of(world)); // the next frame is as before

	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::DOWN); // a fresh press outside the button is for 3D and UI alike
	route_frame();
	BOOST_TEST(left_of(world));
	BOOST_TEST(left_of(ui));
}

BOOST_AUTO_TEST_CASE(Layers_ADragThatStartedIn3DNeverLeaksIntoTheUi)
{
	auto& world = make("level", "3d");
	auto& ui = make_ui("ui", 1, { BUTTON });
	router.set_default_target(inp::input_target{ .set = "level" });
	move_to({ 300, 300 });
	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::DOWN);
	route_frame();
	BOOST_TEST(left_of(world));

	move_to({ 120, 120 }); // the drag crosses the button
	route_frame();
	BOOST_TEST(left_of(world));
	BOOST_TEST(!left_of(ui));

	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::UP);
	route_frame();
	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::DOWN); // now a press on the button is the UI's
	route_frame();
	BOOST_TEST(left_of(ui));
	BOOST_TEST(!left_of(world));
}

BOOST_AUTO_TEST_CASE(Layers_TheKeyboardGoesToTheTopContextThatAsksForIt)
{
	auto& world = make("level", "3d");
	auto& hud = make_ui("hud", 1, { BUTTON });
	auto& field = make_ui("field", 2, {}, true); // a focused text field: no region, keyboard only
	router.set_default_target(inp::input_target{ .set = "level" });
	move_to({ 300, 300 });
	key(KEYBOARD_BUTTONS::W, KEY_ACTION::DOWN);
	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::DOWN);

	route_frame();

	BOOST_TEST(w_of(field));
	BOOST_TEST(!w_of(world));
	BOOST_TEST(!w_of(hud));
	BOOST_TEST(left_of(world)); // the mouse is outside every region: as before
	BOOST_TEST(left_of(hud));

	field.state().ctx().get<inp::input_capture>().keyboard = false; // focus left the field
	route_frame();
	for (auto* context : { &world, &hud, &field }) BOOST_TEST(w_of(*context));
}

// #2249
BOOST_AUTO_TEST_CASE(Text_GoesToTheTopContextThatTakesTheKeyboard_ForTheFrameItWasTyped)
{
	auto& world = make("level", "3d");
	auto& below = make_ui("below", 1, {}, true);
	auto& field = make_ui("field", 2, {}, true);
	router.set_default_target(inp::input_target{ .set = "level" });
	inp::input_event typed;
	typed.construct_payload<core::inp::char_event>(core::inp::char_event{ U'a' });
	source->on_handle_event(nullptr, typed);

	route_frame();

	const auto* heard = field.state().ctx().find<inp::text_input>();
	BOOST_REQUIRE(heard != nullptr);
	BOOST_REQUIRE_EQUAL(heard->events.size(), 1u);
	BOOST_TEST(heard->events[0].characters == "a");
	BOOST_TEST(!world.state().ctx().contains<inp::text_input>());
	BOOST_TEST(!below.state().ctx().contains<inp::text_input>());

	route_frame();
	BOOST_TEST(field.state().ctx().get<inp::text_input>().events.empty());
}

BOOST_AUTO_TEST_CASE(Layers_OnlyTheContextsOfTheWinningTargetAreLayered)
{
	auto& world = make("level", "3d");
	auto& ui = make_ui("ui", 1, { BUTTON });
	auto& play = make("play", "3d", scn::context_kind::play);
	router.bind({ "play", "3d" }, { 0, 0, 400, 200 });
	move_to({ 120, 120 }); // over the ui region of the level set, but the binding feeds the play set
	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::DOWN);

	route_frame();

	BOOST_TEST(left_of(play));
	BOOST_TEST(!left_of(world));
	BOOST_TEST(!left_of(ui));
}

BOOST_AUTO_TEST_CASE(Layers_AHeldButtonWhoseOwnerIsNoLongerFedLeaksToNoOne)
{
	auto& world = make("level", "3d");
	make_ui("ui", 1, { BUTTON });
	router.set_default_target(inp::input_target{ .set = "level" });
	move_to({ 120, 120 });
	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::DOWN);
	route_frame();

	// the target now feeds only the 3D context: the UI is out of the group mid-drag
	router.set_default_target(inp::input_target{ .set = "level", .context = "3d" });
	move_to({ 300, 300 });
	route_frame();
	BOOST_TEST(!left_of(world));

	// the owner is destroyed mid-drag
	router.set_default_target(inp::input_target{ .set = "level" });
	mgr.find_set("level")->destroy_context("ui");
	route_frame();
	BOOST_TEST(!left_of(world));

	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::UP);
	route_frame();
	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::DOWN);
	route_frame();
	BOOST_TEST(left_of(world)); // a new press is routed again
}

BOOST_AUTO_TEST_CASE(Layers_TheReleaseFrameStaysWithTheOwnerEvenOverAHigherRegion)
{
	auto& world = make("level", "3d");
	auto& low = make_ui("hud", 1, { { 0, 0, 200, 200 } });
	auto& top = make_ui("modal", 2, { BUTTON });
	router.set_default_target(inp::input_target{ .set = "level" });
	move_to({ 20, 20 });
	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::DOWN);
	route_frame();
	BOOST_TEST(left_of(low));

	move_to({ 120, 120 }); // dragged over the modal, released there
	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::UP);
	route_frame();
	BOOST_TEST(focus_of(low));
	BOOST_TEST(!focus_of(top)); // it never saw the press, so it does not see the release
	BOOST_TEST(!focus_of(world));
	BOOST_TEST(!router.hold("level").active); // cleared at the end of the release pass

	route_frame();
	BOOST_TEST(focus_of(top)); // the next frame is routed by position again
}

BOOST_AUTO_TEST_CASE(Layers_AHoldOfOneSetDoesNotGateAnother)
{
	auto& world = make("level", "3d");
	make_ui("ui", 1, { BUTTON });
	auto& play_world = make("play", "3d", scn::context_kind::play);
	auto& play_ui = make("play", "ui", scn::context_kind::play);
	play_ui.set_input_layer(1);
	play_ui.state().ctx().emplace<inp::input_capture>(inp::input_capture{ { BUTTON }, false });
	router.set_default_target(inp::input_target{ .set = "level" });
	move_to({ 300, 300 });
	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::DOWN);
	route_frame();
	BOOST_TEST(left_of(world));
	BOOST_TEST(router.hold("level").active);
	BOOST_TEST(!router.hold("play").active);

	// the button stays down, the target changes to the play set whose UI is under the cursor
	router.set_default_target(inp::input_target{ .set = "play" });
	move_to({ 120, 120 });
	route_frame();
	BOOST_TEST(router.hold("level").active);
	BOOST_TEST(router.hold("play").captured);
	BOOST_TEST(left_of(play_ui));
	BOOST_TEST(!left_of(play_world));
}

BOOST_AUTO_TEST_CASE(Layers_LosingTheWindowFocusMidDragReleasesTheHold)
{
	auto& world = make("level", "3d");
	auto& ui = make_ui("ui", 1, { BUTTON });
	router.set_default_target(inp::input_target{ .set = "level" });
	inp::input_system input;
	const wnd::handle window = reinterpret_cast<wnd::handle>(std::uintptr_t{ 1 });
	input.push_input_layer(window, { source, false });

	move_to({ 120, 120 });
	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::DOWN);
	route_frame();
	BOOST_TEST(router.hold("level").active);

	input.on_window_focus_lost(window); // the release never arrives
	route_frame();
	BOOST_TEST(!router.hold("level").active);
	BOOST_TEST(!left_of(ui));
	BOOST_TEST(!left_of(world));

	move_to({ 300, 300 });
	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::DOWN); // the next press is free
	route_frame();
	BOOST_TEST(left_of(world));
	BOOST_TEST(left_of(ui));
}

BOOST_AUTO_TEST_CASE(Layers_TheFirstButtonDecidesTheOwnerWhileAnyButtonIsHeld)
{
	auto& world = make("level", "3d");
	auto& ui = make_ui("ui", 1, { BUTTON });
	router.set_default_target(inp::input_target{ .set = "level" });
	move_to({ 120, 120 });
	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::DOWN);
	route_frame();

	move_to({ 300, 300 });
	click(MOUSE_BUTTONS::RIGHT, KEY_ACTION::DOWN); // pressed over 3D while the left one is held on the UI
	route_frame();
	BOOST_TEST(state_of(ui).mouse[idx(MOUSE_BUTTONS::RIGHT)]);
	BOOST_TEST(!state_of(world).mouse[idx(MOUSE_BUTTONS::RIGHT)]);

	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::UP); // left released, right still held
	route_frame();
	BOOST_TEST(state_of(ui).mouse[idx(MOUSE_BUTTONS::RIGHT)]);
	BOOST_TEST(!state_of(world).mouse[idx(MOUSE_BUTTONS::RIGHT)]);

	click(MOUSE_BUTTONS::RIGHT, KEY_ACTION::UP);
	route_frame();
	route_frame();
	BOOST_TEST(!router.hold("level").active);
	BOOST_TEST(focus_of(world));
}

BOOST_AUTO_TEST_CASE(Layers_TheContextKeepsItsInputLayer)
{
	scn::world_context ctx(1, "x");
	BOOST_TEST(ctx.input_layer() == 0);
	ctx.set_input_layer(1);
	BOOST_TEST(ctx.input_layer() == 1);
}

BOOST_AUTO_TEST_CASE(GameView_InEditModeWithoutAPlaySetLeavesEveryLevelContextNeutral)
{
	auto shared_mgr = std::make_shared<scn::context_manager>(*rs, *assembler, sf, hot);
	shared_mgr->create_context("level", "w", scn::context_kind::level, { "test::probe_input" });
	shared_mgr->create_context("level", "v", scn::context_kind::level, { "test::probe_input" });
	edt::editor_services services;
	edt::scene_document state;
	services.ctx_manager = shared_mgr;
	state.world_descs.emplace_back();
	state.world_names.push_back("w");

	// No play set: the Game view binds nothing, even though it is hovered.
	BOOST_TEST(!edt::active_play_input_target(services, state).has_value());
	if (auto target = edt::active_play_input_target(services, state)) router.bind(*target, LEFT_RECT);
	move_to({ 50, 50 });
	key(KEYBOARD_BUTTONS::W, KEY_ACTION::DOWN);

	gs::route_input(router, *shared_mgr);
	for (auto* name : { "w", "v" }) {
		auto& context = *shared_mgr->find("level", name);
		BOOST_TEST(!focus_of(context));
		BOOST_TEST(!state_of(context).keyboard[idx(KEYBOARD_BUTTONS::W)]);
	}

	// The viewport target is unchanged: the level context.
	BOOST_TEST((edt::active_input_target(services, state) == inp::input_target{ "level", "w" }));

	// With a play twin the Game view feeds it.
	shared_mgr->create_set("play");
	shared_mgr->create_context("play", "w", scn::context_kind::play, { "test::probe_input" });
	BOOST_TEST((edt::active_play_input_target(services, state) == inp::input_target{ "play", "w" }));
}

BOOST_AUTO_TEST_CASE(EditorTargets_ViewportPrefersThePlayTwinThenTheLevelThenNothing)
{
	auto shared_mgr = std::make_shared<scn::context_manager>(*rs, *assembler, sf, hot);
	edt::editor_services services;
	edt::scene_document state;
	services.ctx_manager = shared_mgr;

	// No active world: nothing to feed.
	BOOST_TEST(!edt::active_input_target(services, state).has_value());
	BOOST_TEST(!edt::active_play_input_target(services, state).has_value());

	state.world_descs.emplace_back();
	state.world_names.push_back("w");

	// Active world named, but the level has no such context.
	BOOST_TEST(!edt::active_input_target(services, state).has_value());

	shared_mgr->create_context("level", "w", scn::context_kind::level);
	BOOST_TEST((edt::active_input_target(services, state) == inp::input_target{ "level", "w" }));
	BOOST_TEST(!edt::active_play_input_target(services, state).has_value());

	shared_mgr->create_set("play");
	shared_mgr->create_context("play", "w", scn::context_kind::play);
	BOOST_TEST((edt::active_input_target(services, state) == inp::input_target{ "play", "w" }));
	BOOST_TEST((edt::active_play_input_target(services, state) == inp::input_target{ "play", "w" }));

	services.ctx_manager.reset(); // the manager is gone
	BOOST_TEST(!edt::active_input_target(services, state).has_value());
	BOOST_TEST(!edt::active_play_input_target(services, state).has_value());
}

// ---------------------------------------------------------------- input stack (#623)

BOOST_AUTO_TEST_CASE(Stack_EqualInputLayersAreOrderedByTheLevelFileNotByTheWorldId)
{
	auto& lower_id = make_ui("lower_id", 0, { BUTTON });
	auto& earlier_in_file = make_ui("earlier_in_file", 0, { BUTTON });
	lower_id.set_desc_index(5);
	earlier_in_file.set_desc_index(1);
	router.set_default_target(inp::input_target{ .set = "level" });
	move_to({ 120, 120 });
	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::DOWN);

	route_frame();

	BOOST_TEST(left_of(earlier_in_file));
	BOOST_TEST(!left_of(lower_id));
}

BOOST_AUTO_TEST_CASE(Stack_TheOrderOfALevelDefaultBeatsTheInputLayerOfTheWorld)
{
	auto& by_layer = make_ui("by_layer", 3, { BUTTON });
	auto& by_default = make_ui("by_default", 0, { BUTTON });
	scn::input_stack_desc above;
	above.order = 7;
	by_default.set_input_stack(above);
	router.set_default_target(inp::input_target{ .set = "level" });
	move_to({ 120, 120 });
	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::DOWN);

	route_frame();

	BOOST_TEST(left_of(by_default));
	BOOST_TEST(!left_of(by_layer));
}

BOOST_AUTO_TEST_CASE(Stack_MovementOverAUiRegionStillReachesThe3DWorld_ButAClickOverItDoesNot)
{
	auto& world = make("level", "3d");
	auto& ui = make_ui("ui", 1, { BUTTON });
	router.bind({ "level", "" }, { 0, 0, 400, 200 });
	move_to({ 110, 120 });
	route_frame();
	move_to({ 120, 125 }); // hovering the button, nothing pressed

	route_frame();

	BOOST_TEST((state_of(world).mouse_dir != glm::vec2{ 0 }));
	BOOST_TEST(focus_of(world));
	BOOST_TEST(focus_of(ui));
	BOOST_TEST(!left_of(world));

	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::DOWN);
	route_frame();
	BOOST_TEST(left_of(ui));
	BOOST_TEST(!left_of(world));
	BOOST_TEST(!focus_of(world));
}

BOOST_AUTO_TEST_CASE(Stack_ALevelDefaultThatBlocksBelowTakesEverythingFromTheWorldsBelow)
{
	auto& world = make("level", "3d");
	auto& menu = make("level", "menu");
	menu.set_input_layer(2);
	scn::input_stack_desc modal;
	modal.block_below = true;
	menu.set_input_stack(modal);
	router.set_default_target(inp::input_target{ .set = "level" });
	move_to({ 300, 150 });
	key(KEYBOARD_BUTTONS::W, KEY_ACTION::DOWN);
	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::DOWN);

	route_frame();

	BOOST_TEST(w_of(menu));
	BOOST_TEST(left_of(menu));
	BOOST_TEST(focus_of(menu));
	BOOST_TEST(!w_of(world));
	BOOST_TEST(!left_of(world));
	BOOST_TEST(!focus_of(world));
	BOOST_TEST((state_of(world).mouse_pos == glm::vec2{ 300, 150 }));
}

BOOST_AUTO_TEST_CASE(Stack_ALevelDefaultKeyIsTakenFromTheWorldsBelow_AndAnUnknownKeyNameIsIgnored)
{
	auto& world = make("level", "3d");
	auto& hud = make("level", "hud");
	hud.set_input_layer(1);
	scn::input_stack_desc keys;
	keys.keys = { "W", "NOT_A_KEY" };
	hud.set_input_stack(keys);
	router.set_default_target(inp::input_target{ .set = "level" });
	move_to({ 300, 150 });
	key(KEYBOARD_BUTTONS::W, KEY_ACTION::DOWN);
	key(KEYBOARD_BUTTONS::S, KEY_ACTION::DOWN);

	route_frame();

	BOOST_TEST(w_of(hud));
	BOOST_TEST(!w_of(world));
	BOOST_TEST(state_of(world).keyboard[idx(KEYBOARD_BUTTONS::S)]);
	BOOST_TEST(state_of(hud).keyboard[idx(KEYBOARD_BUTTONS::S)]);
}

BOOST_AUTO_TEST_CASE(Stack_AnInactiveDefaultLayerReceivesNothingAndTakesNothing)
{
	auto& world = make("level", "3d");
	auto& menu = make("level", "menu");
	menu.set_input_layer(2);
	scn::input_stack_desc closed;
	closed.block_below = true;
	closed.active = false;
	menu.set_input_stack(closed);
	router.set_default_target(inp::input_target{ .set = "level" });
	key(KEYBOARD_BUTTONS::W, KEY_ACTION::DOWN);
	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::DOWN);

	route_frame();

	BOOST_TEST(w_of(world));
	BOOST_TEST(left_of(world));
	BOOST_TEST(!w_of(menu));
	BOOST_TEST(!left_of(menu));
	BOOST_TEST(!focus_of(menu));
}

BOOST_AUTO_TEST_CASE(Stack_InAnEditSetTheStackStillLimitsTheRawInput)
{
	auto& world = make("level", "3d");
	auto& menu = make("level", "menu");
	mgr.find_set("level")->set_mode(ecs::run_mode::edit);
	menu.set_input_layer(2);
	scn::input_stack_desc modal;
	modal.block_below = true;
	menu.set_input_stack(modal);
	router.set_default_target(inp::input_target{ .set = "level" });
	key(KEYBOARD_BUTTONS::W, KEY_ACTION::DOWN);
	click(MOUSE_BUTTONS::LEFT, KEY_ACTION::DOWN);

	route_frame();

	BOOST_TEST((mgr.find_set("level")->mode() == ecs::run_mode::edit));
	BOOST_TEST(w_of(menu));
	BOOST_TEST(!w_of(world));
	BOOST_TEST(!left_of(world));
}

BOOST_AUTO_TEST_CASE(Stack_HoldsTheBaseLayerOfEveryWorldOfTheSetAndForgetsTheWorldsThatAreGoneAndTheSet)
{
	make("level", "3d");
	make("level", "ui");
	router.set_default_target(inp::input_target{ .set = "level" });
	route_frame();
	BOOST_TEST(router.stack("level").size() == 2u);
	BOOST_TEST(router.stack("level").find("ui", "world") != nullptr);

	mgr.find_set("level")->destroy_context("ui");
	route_frame();
	BOOST_TEST(router.stack("level").size() == 1u);

	router.forget_set("level");
	BOOST_TEST(router.stack("level").size() == 0u);
}

// ---------------------------------------------------------------- update stage

BOOST_AUTO_TEST_CASE(UpdateStage_RoutesBeforeTheContextsRunAndRebuildsTheBindingsEveryFrame)
{
	ds::app_data_storage storage;
	auto& stages = storage.construct<app::frame_stage_registry>();
	app::register_core_frame_stages(stages);
	gs::register_scene_frame_stages(stages);
	storage.construct<app::app_loop_service_interface, app::loop_service>(stages);

	// The storage gets its own manager, source and router, as the engine registers them.
	storage.construct<inp::ecs_input_manager>();
	auto& stage_mgr = storage.construct<scn::context_manager>(*rs, *assembler, sf, hot);
	auto& stage_router = storage.construct<inp::input_router>(storage.require_shared<inp::ecs_input_manager>());

	stage_mgr.create_context("level", "a", scn::context_kind::level, { "test::probe_input" }).state().ctx().emplace<probe>();
	stage_mgr.create_context("level", "b", scn::context_kind::level, { "test::probe_input" }).state().ctx().emplace<probe>();
	auto& pa = stage_mgr.find("level", "a")->state().ctx().get<probe>();
	auto& pb = stage_mgr.find("level", "b")->state().ctx().get<probe>();

	auto& raw = storage.require<inp::ecs_input_manager>();
	inp::input_event move;
	move.construct_payload<core::inp::cursor_move_event>(core::inp::cursor_move_event{ glm::vec2{ 50, 50 } });
	raw.on_handle_event(nullptr, move);
	inp::input_event w;
	w.construct_payload<core::inp::keyboard_event>(core::inp::keyboard_event{ KEYBOARD_BUTTONS::W, KEY_ACTION::DOWN });
	raw.on_handle_event(nullptr, w);

	stage_router.bind({ "level", "a" }, LEFT_RECT);

	int frames = 0;
	stages.add_stage("test_frame_counter", app::builtin_stage::present, app::stage_side::after,
		[&frames](app::stage_context& c) {
			if (++frames >= 1) c.storage.require<app::app_loop_service_interface>().request_stop();
		});
	app::application application;
	BOOST_TEST(application.run(storage) == 0);

	BOOST_TEST(pa.runs == 1);
	BOOST_TEST(pa.focus);
	BOOST_TEST(pa.key_w);
	BOOST_TEST(pb.runs == 1);
	BOOST_TEST(!pb.focus);
	BOOST_TEST(!pb.key_w);
	BOOST_TEST(stage_router.binding_count() == 0u); // consumed: the panels bind again next frame
}

// #567: the tape stands between the devices and the routing, around the frame of the worlds.
BOOST_AUTO_TEST_CASE(UpdateStage_RunsTheTapeBetweenTheDevicesAndTheWorlds)
{
	struct scripted_tape final : gs::input_tape
	{
		scripted_tape(inp::input_router& router, const probe& seen) : router(router), seen(seen) {}
		void begin_frame(gs::tape_frame&) override
		{
			runs_at_begin = seen.runs;
			inp::input_state state;
			state.keyboard[idx(KEYBOARD_BUTTONS::W)] = true;
			router.substitute({ .set = "level", .state = state, .feed = { .from = inp::input_feed::source::window }, .owner = this });
		}
		void end_frame() override { runs_at_end = seen.runs; }
		void abandon() noexcept override {}

		inp::input_router& router;
		const probe& seen;
		int runs_at_begin = -1;
		int runs_at_end = -1;
	};

	ds::app_data_storage storage;
	auto& stages = storage.construct<app::frame_stage_registry>();
	app::register_core_frame_stages(stages);
	gs::register_scene_frame_stages(stages);
	storage.construct<app::app_loop_service_interface, app::loop_service>(stages);
	storage.construct<inp::ecs_input_manager>();
	auto& stage_mgr = storage.construct<scn::context_manager>(*rs, *assembler, sf, hot);
	auto& stage_router = storage.construct<inp::input_router>(storage.require_shared<inp::ecs_input_manager>());
	auto& seen = stage_mgr.create_context("level", "a", scn::context_kind::level, { "test::probe_input" }).state().ctx().emplace<probe>();
	const auto tape = std::make_shared<scripted_tape>(stage_router, seen);
	storage.construct<gs::input_tape_slot>().tape = tape;

	stages.add_stage("test_stop", app::builtin_stage::present, app::stage_side::after,
		[](app::stage_context& c) { c.storage.require<app::app_loop_service_interface>().request_stop(); });
	app::application application;
	BOOST_TEST(application.run(storage) == 0);

	BOOST_TEST(tape->runs_at_begin == 0);
	BOOST_TEST(tape->runs_at_end == 1);
	// No device sent it.
	BOOST_TEST(seen.key_w);
	BOOST_TEST(!storage.require<inp::ecs_input_manager>().raw().keyboard[idx(KEYBOARD_BUTTONS::W)]);
}

// ---------------------------------------------------------------- stack commands (#625)

BOOST_AUTO_TEST_CASE(StackCommands_WaitForTheSetAndComeOutOnceInOrder)
{
	inp::stack_layer_desc menu;
	menu.name = "menu";
	router.queue_command("level", { .kind = inp::stack_command_kind::push, .world = "a", .layer = menu });
	router.queue_command("level", { .kind = inp::stack_command_kind::remove, .world = "a", .name = "menu" });
	router.queue_command("other", { .kind = inp::stack_command_kind::set_world_active, .world = "b", .active = false });

	const auto taken = router.take_commands("level");
	BOOST_REQUIRE_EQUAL(taken.size(), 2u);
	BOOST_TEST((taken[0].kind == inp::stack_command_kind::push));
	BOOST_TEST((taken[1].kind == inp::stack_command_kind::remove));
	BOOST_TEST(router.take_commands("level").empty());
	BOOST_TEST(router.take_commands("other").size() == 1u);
}

BOOST_AUTO_TEST_CASE(StackCommands_TheQueuesOfSetsThatAreNotThereAreDropped_AndAFreshSetGetsNoOldOnes)
{
	router.queue_command("level", { .kind = inp::stack_command_kind::set_world_active, .world = "a", .active = false });
	router.queue_command("play", { .kind = inp::stack_command_kind::set_world_active, .world = "a", .active = false });
	router.queue_command("play", { .kind = inp::stack_command_kind::remove, .world = "a", .name = "menu" });
	router.queue_command("typo", { .kind = inp::stack_command_kind::remove, .world = "a", .name = "menu" });

	const auto dropped = router.drop_commands_except({ "level" });
	BOOST_REQUIRE_EQUAL(dropped.size(), 2u);
	std::size_t count = 0;
	for (const auto& item : dropped) count += item.edges;
	BOOST_TEST(count == 3u);
	BOOST_TEST(router.take_commands("level").size() == 1u);
	BOOST_TEST(router.take_commands("play").empty());
	BOOST_TEST(router.drop_commands_except({ "level" }).empty());

	router.queue_command("play", { .kind = inp::stack_command_kind::remove, .world = "a", .name = "menu" });
	router.forget_commands("play");
	BOOST_TEST(router.take_commands("play").empty());
}

BOOST_AUTO_TEST_CASE(StackCommands_GoWithTheSet)
{
	router.queue_command("level", { .kind = inp::stack_command_kind::set_world_active, .world = "a", .active = false });
	router.forget_set("level");
	BOOST_TEST(router.take_commands("level").empty());
}

// ---------------------------------------------------------------- inject (#624)

BOOST_AUTO_TEST_CASE(Inject_WaitsForTheSetAndComesOutOnceInOrder)
{
	router.inject({ "level", "a" }, "Jump", inp::action_edge::pressed);
	router.inject({ "level", "b" }, "Fire", inp::action_edge::pressed);
	router.inject({ "level", "a" }, "Jump", inp::action_edge::released);
	router.inject({ "other", "a" }, "Jump", inp::action_edge::pressed);

	const auto taken = router.take_injected("level");
	BOOST_REQUIRE_EQUAL(taken.size(), 3u);
	BOOST_TEST(taken[0].world == "a");
	BOOST_TEST(taken[0].action == "Jump");
	BOOST_TEST((taken[0].edge == inp::action_edge::pressed));
	BOOST_TEST(taken[1].world == "b");
	BOOST_TEST((taken[2].edge == inp::action_edge::released));
	BOOST_TEST(router.take_injected("level").empty());
	BOOST_TEST(router.take_injected("other").size() == 1u);
}

BOOST_AUTO_TEST_CASE(Inject_WithoutAWorld_IsDropped)
{
	router.inject({ "level", "" }, "Jump", inp::action_edge::pressed);
	BOOST_TEST(router.take_injected("level").empty());
}

BOOST_AUTO_TEST_CASE(Inject_TheQueuesOfSetsThatAreNotThereAreDropped_AndTheOthersStay)
{
	router.inject({ "level", "a" }, "Jump", inp::action_edge::pressed);
	router.inject({ "play", "a" }, "Jump", inp::action_edge::pressed);
	router.inject({ "play", "b" }, "Jump", inp::action_edge::released);
	router.inject({ "typo", "a" }, "Jump", inp::action_edge::pressed);

	const auto dropped = router.drop_injected_except({ "level" });
	BOOST_REQUIRE_EQUAL(dropped.size(), 2u);
	std::size_t edges = 0;
	for (const auto& item : dropped) edges += item.edges;
	BOOST_TEST(edges == 3u);
	BOOST_TEST(router.take_injected("level").size() == 1u);
	BOOST_TEST(router.take_injected("play").empty());
	BOOST_TEST(router.drop_injected_except({ "level" }).empty());
}

BOOST_AUTO_TEST_CASE(Inject_AQueueThatIsNotTakenStopsAtTheLimit_ForEachSet)
{
	for (std::size_t i = 0; i < inp::input_router::injection_limit + 50; ++i) {
		router.inject({ "level", "a" }, "Jump", i % 2 == 0 ? inp::action_edge::pressed : inp::action_edge::released);
	}
	router.inject({ "other", "a" }, "Jump", inp::action_edge::pressed);
	BOOST_TEST(router.take_injected("level").size() == inp::input_router::injection_limit);
	BOOST_TEST(router.take_injected("other").size() == 1u);

	router.inject({ "level", "a" }, "Jump", inp::action_edge::pressed);
	BOOST_TEST(router.take_injected("level").size() == 1u);
}

BOOST_AUTO_TEST_CASE(Inject_ASetThatStartsAfreshDoesNotGetWhatWasQueuedBefore)
{
	router.inject({ "play", "a" }, "Jump", inp::action_edge::pressed);
	router.forget_injected("play");
	BOOST_TEST(router.take_injected("play").empty());
}

BOOST_AUTO_TEST_CASE(Warnings_AreSaidOncePerSession_AndAgainAfterTheSetIsForgotten)
{
	BOOST_TEST(router.warn_once("play", "#key"));
	BOOST_TEST(!router.warn_once("play", "#key"));
	BOOST_TEST(router.warn_once("play", "#other"));
	BOOST_TEST(router.warn_once("level", "#key"));

	router.forget_set("play");
	BOOST_TEST(router.warn_once("play", "#key"));
	BOOST_TEST(!router.warn_once("level", "#key"));
}

BOOST_AUTO_TEST_CASE(Inject_GoesWithTheSet)
{
	router.inject({ "level", "a" }, "Jump", inp::action_edge::pressed);
	router.forget_set("level");
	BOOST_TEST(router.take_injected("level").empty());
}

BOOST_AUTO_TEST_CASE(StackCommands_AQueueThatIsNotTakenStopsAtTheLimit_ForEachSet)
{
	for (std::size_t i = 0; i < inp::input_router::command_limit + 50; ++i) {
		router.queue_command("level", { .kind = inp::stack_command_kind::set_world_active, .world = "a", .active = i % 2 == 0 });
	}
	router.queue_command("other", { .kind = inp::stack_command_kind::set_world_active, .world = "a", .active = false });
	BOOST_TEST(router.take_commands("level").size() == inp::input_router::command_limit);
	BOOST_TEST(router.take_commands("other").size() == 1u);

	router.queue_command("level", { .kind = inp::stack_command_kind::set_world_active, .world = "a", .active = false });
	BOOST_TEST(router.take_commands("level").size() == 1u);
}

BOOST_AUTO_TEST_CASE(RemoveOwner_TakesTheModulesLayersFromEverySet_AndItsQueuedCommands)
{
	inp::stack_layer_desc module_layer;
	module_layer.name = "menu";
	module_layer.owner = inp::layer_owner::module;
	inp::stack_layer_desc editor_layer;
	editor_layer.name = "tool";
	editor_layer.owner = inp::layer_owner::editor;
	router.stack("level").put("a", 0, module_layer);
	router.stack("play").put("a", 0, module_layer);
	router.stack("play").put("a", 0, editor_layer);
	router.queue_command("play", { .kind = inp::stack_command_kind::set_world_active, .world = "a", .active = false, .source = inp::layer_owner::module });

	router.remove_owner(inp::layer_owner::module);

	BOOST_TEST(router.stack("level").size() == 0u);
	BOOST_TEST(router.stack("play").size() == 1u);
	BOOST_TEST(router.stack("play").find("a", "tool") != nullptr);
	BOOST_TEST(router.take_commands("play").empty());
}

BOOST_AUTO_TEST_CASE(Liveness_EndsWithTheRouter)
{
	std::weak_ptr<inp::input_router*> token;
	{
		inp::input_router other{ source };
		token = other.liveness();
		BOOST_TEST(!token.expired());
	}
	BOOST_TEST(token.expired());
}

// #2310: the shipped game binds no rect, and its window is the view.
BOOST_AUTO_TEST_CASE(TheMouseStepOfTheDefaultTargetIsInHalvesOfTheWindow)
{
	router.set_default_target(inp::input_target{ .set = "level" });
	router.set_window_size({ 400, 200 });
	move_to({ 100.f, 100.f });
	source->reset_frame_deltas();
	move_to({ 120.f, 90.f });
	const inp::routed_input out = router.route("level", "any");
	BOOST_TEST(out.focused);
	BOOST_TEST(out.state.mouse_dir.x == -0.1f);
	BOOST_TEST(out.state.mouse_dir.y == 0.1f);
}

BOOST_AUTO_TEST_SUITE_END()
