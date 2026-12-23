#include <boost/test/unit_test.hpp>

#include "ui_sandbox_scene.hpp"
#include <snk/game/gs_input_routing.h>
#include <snk/input/inp_ecs_input_manager.h>
#include <snk/input/inp_events.hpp>
#include <snk/input/inp_input_router.h>
#include <snk/scene/scn_text.h>
#include <snk/scene/ui/scn_ui_grid.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/scene/ui/scn_ui_pointer.h>
#include <snk/scene/ui/scn_ui_state.h>

#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// The sandbox's UI scene without GL (#1638): its layout at the two acceptance resolutions and UI scales, and input
// through its screen display as a player gives it.

namespace
{
	using core::inp::KEY_ACTION;
	using core::inp::KEYBOARD_BUTTONS;
	using core::inp::MOUSE_BUTTONS;

	constexpr float k_reference_height = 1080.f;
	constexpr int k_settle_frames = 8;

	struct ui_scene_input_fixture : test_util::ui_scene_fixture
	{
		ui_scene_input_fixture()
			: source(std::make_shared<inp::ecs_input_manager>())
			, router(storage.construct<inp::input_router>(source))
		{}

		void open(glm::ivec2 window_size, float player_scale)
		{
			window = window_size;
			scale = window_size.y / k_reference_height * player_scale;
			load_scene(window_size, player_scale);
			frames(k_settle_frames);
		}

		void frames(int count)
		{
			for (int i = 0; i < count; ++i) {
				router.bind_game_view({ "level", "room" }, { 0, 0, window.x, window.y });
				test_util::pump(tasks);
				BOOST_REQUIRE_EQUAL(run_frames(1), 1);
				source->reset_frame_deltas();
			}
		}

		const scn::ui_rect& rect_of(entt::entity e) { return state_of("hud").get<scn::ui_rect>(e); }

		// The middle of a HUD element, in window pixels.
		glm::vec2 middle(entt::entity e) { return (rect_of(e).min + rect_of(e).max) * 0.5f * scale; }

		template<class Event>
		void send(Event event)
		{
			inp::input_event out;
			out.construct_payload<Event>(event);
			source->on_handle_event(nullptr, out);
		}

		void move_to(glm::vec2 at) { send(core::inp::cursor_move_event{ at }); }
		void left(KEY_ACTION action) { send(core::inp::mouse_click_event{ MOUSE_BUTTONS::LEFT, action }); }

		void click(entt::entity e)
		{
			move_to(middle(e));
			frames(2);
			left(KEY_ACTION::DOWN);
			frames(1);
			left(KEY_ACTION::UP);
			frames(k_settle_frames);
		}

		std::string text_of(entt::entity e) { return state_of("hud").get<scn::text_component>(e).text; }
		entt::entity focused()
		{
			const auto* focus = state_of("hud").ctx().find<scn::ui_focus>();
			return focus ? focus->element : entt::entity{ entt::null };
		}

		// The live card that shows item `index`.
		entt::entity card(int index)
		{
			for (const auto [e, item] : state_of("hud").view<const scn::ui_item>().each()) {
				if (item.index == index) return e;
			}
			BOOST_REQUIRE_MESSAGE(false, "no card for item " << index);
			return entt::null;
		}

		bool dialog_open()
		{
			const auto* state = state_of("hud").ctx().find<sandbox::ui_scene_state>();
			return state && state_of("hud").valid(state->dialog);
		}

		std::shared_ptr<inp::ecs_input_manager> source;
		inp::input_router& router;
		glm::ivec2 window{ 0 };
		float scale = 1.f;
	};

	bool inside(const scn::ui_rect& inner, const scn::ui_rect& outer)
	{
		return inner.min.x >= outer.min.x && inner.min.y >= outer.min.y && inner.max.x <= outer.max.x && inner.max.y <= outer.max.y;
	}

	bool overlap(const scn::ui_rect& a, const scn::ui_rect& b)
	{
		return a.min.x < b.max.x && b.min.x < a.max.x && a.min.y < b.max.y && b.min.y < a.max.y;
	}
}

BOOST_FIXTURE_TEST_SUITE(UiSandboxSceneTests, ui_scene_input_fixture)

BOOST_AUTO_TEST_CASE(TheScene_FitsBothResolutions_AtBothScales)
{
	load_scene({ 1920, 1080 }, 1.f);
	for (const glm::ivec2 size : { glm::ivec2{ 1920, 1080 }, glm::ivec2{ 1280, 800 } }) {
		for (const float player_scale : { 1.f, 1.5f }) {
			BOOST_TEST_CONTEXT(size.x << "x" << size.y << " at " << player_scale) {
				window = size;
				auto& room = state_of("room");
				room.get<scn::camera_component>(room.view<scn::camera_component>().front()).m_viewport =
					scn::viewport{ glm::ivec4{ 0, 0, size } };
				room.patch<scn::display_fit>(room.view<scn::display_fit>().front(),
					[player_scale](scn::display_fit& fit) { fit.player_scale = player_scale; });
				frames(k_settle_frames);

				auto& reg = state_of("hud");
				const auto* problems = reg.ctx().find<scn::ui_layout_problems>();
				BOOST_TEST((!problems || problems->rows.empty()), (problems && !problems->rows.empty() ? problems->rows.front() : std::string{}));
				const glm::vec2 units = reg.get<scn::ui_root>(reg.view<scn::ui_root>().front()).size;
				const scn::ui_rect screen{ { 0.f, 0.f }, units };

				std::vector<entt::entity> buttons;
				for (const std::string_view name : { "open_dialog", "disabled", "toggle" }) buttons.push_back(hud_node(name));
				for (std::size_t i = 0; i < buttons.size(); ++i) {
					BOOST_TEST(inside(rect_of(buttons[i]), rect_of(hud_node("header"))));
					for (std::size_t j = i + 1; j < buttons.size(); ++j) BOOST_TEST(!overlap(rect_of(buttons[i]), rect_of(buttons[j])));
				}
				const scn::ui_rect selection = rect_of(hud_node("selection"));
				BOOST_TEST(inside(selection, screen));
				for (const std::string_view name : { "selected_art", "selected_name", "description", "badge" }) {
					BOOST_TEST(inside(rect_of(hud_node(name)), selection), name);
				}
				BOOST_TEST(!overlap(rect_of(hud_node("cards")), selection));
				const std::size_t live = reg.view<scn::ui_item>().size();
				BOOST_TEST(live > 0u);
				BOOST_TEST(live <= 100u);
			}
		}
	}
}

BOOST_AUTO_TEST_CASE(ButtonStates_FocusMovesByPresses_AndEscapeTakesItAway)
{
	open({ 1920, 1080 }, 1.f);
	auto& reg = state_of("hud");
	const entt::entity toggle = hud_node("toggle");
	const entt::entity disabled = hud_node("disabled");

	move_to(middle(toggle));
	frames(2);
	BOOST_TEST(scn::ui_states_of(reg, toggle).has(scn::ui_state_flag::hovered));
	left(KEY_ACTION::DOWN);
	frames(1);
	BOOST_TEST(scn::ui_states_of(reg, toggle).has(scn::ui_state_flag::pressed));
	left(KEY_ACTION::UP);
	frames(1);
	BOOST_CHECK(focused() == toggle);
	BOOST_TEST(scn::ui_states_of(reg, toggle).has(scn::ui_state_flag::focused));

	BOOST_TEST(scn::ui_states_of(reg, disabled).has(scn::ui_state_flag::disabled));
	click(disabled);
	BOOST_CHECK(focused() == entt::entity{ entt::null });

	click(toggle);
	click(card(0));
	BOOST_CHECK(focused() == card(0));
	send(core::inp::keyboard_event{ KEYBOARD_BUTTONS::ESCAPE, KEY_ACTION::DOWN });
	frames(2);
	BOOST_CHECK(focused() == entt::entity{ entt::null });
}

BOOST_AUTO_TEST_CASE(AClickedCard_IsShownBesideTheGrid)
{
	open({ 1280, 800 }, 1.f);
	click(card(2));
	BOOST_TEST(text_of(hud_node("selected_name")) == text_of(hud_node("name", card(2))));
	BOOST_TEST(text_of(hud_node("selected_name")).ends_with("№3"));
}

BOOST_AUTO_TEST_CASE(TheDialog_OpensFromItsButton_KeepsThePointer_AndCloses)
{
	open({ 1920, 1080 }, 1.5f);
	click(hud_node("open_dialog"));
	BOOST_REQUIRE(dialog_open());
	const entt::entity dialog = state_of("hud").ctx().get<sandbox::ui_scene_state>().dialog;

	const std::string before = text_of(hud_node("selected_name"));
	click(card(0));
	BOOST_TEST(text_of(hud_node("selected_name")) == before);
	BOOST_TEST(dialog_open());

	click(hud_node("cancel", dialog));
	BOOST_TEST(!dialog_open());
}

BOOST_AUTO_TEST_CASE(TheGrid_ScrollsByTheWheel_WithAFewLiveCards)
{
	open({ 1920, 1080 }, 1.f);
	auto& reg = state_of("hud");
	const entt::entity cards = hud_node("cards");
	const std::size_t live = reg.view<scn::ui_item>().size();

	move_to(middle(cards));
	frames(2);
	for (int i = 0; i < 20; ++i) {
		send(core::inp::scroll_move_event{ glm::vec2{ 0.f, -1.f } });
		frames(1);
	}
	const float wheeled = reg.get<scn::ui_scroll>(cards).offset;
	BOOST_TEST(wheeled > 1000.f);
	BOOST_TEST(reg.view<scn::ui_item>().size() <= live + 16u);
}

BOOST_AUTO_TEST_SUITE_END()
