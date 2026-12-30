#include <boost/test/unit_test.hpp>

#include "ui_sandbox_scene.hpp"
#include <snk/scene/level/scn_screen_anchor.h>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/scn_text.h>
#include <snk/scene/ui/scn_ui_grid.h>
#include <snk/scene/ui/scn_ui_line.h>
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
	using test_util::ui_scene_input_fixture;
	using test_util::k_settle_frames;
	using core::inp::KEY_ACTION;
	using core::inp::KEYBOARD_BUTTONS;
	using core::inp::MOUSE_BUTTONS;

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
				BOOST_TEST((units == scn::ui_root_size_for(size, scn::ui_scale(static_cast<float>(size.y), 1080.f, player_scale))));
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

BOOST_AUTO_TEST_CASE(TheHudCamera_DrawsWithTheUiPipelineOfTheSdk)
{
	load_scene({ 1920, 1080 }, 1.f);
	auto& reg = state_of("hud");
	const auto cameras = reg.view<scn::camera_pipeline>();
	BOOST_REQUIRE_EQUAL(cameras.size(), 1u);
	BOOST_TEST(reg.get<scn::camera_pipeline>(cameras.front()).pipeline.view() == "engine://pipelines/ui.pipeline.desc");
}

BOOST_AUTO_TEST_CASE(EveryElementOnTheScreen_IsInsideTheClipOfTheHudCamera)
{
	open({ 1920, 1080 }, 1.f);
	auto& reg = state_of("hud");
	const entt::entity eye = reg.view<scn::camera_component>().front();
	const glm::ivec4 viewport{ 0, 0, reg.get<scn::camera_component>(eye).m_viewport.size };
	const glm::mat4 clip_from_world = scn::camera_projection_matrix(reg, eye, viewport)
		* glm::inverse(reg.get<scn::world_transform>(eye).world);
	const glm::vec2 units = reg.get<scn::ui_root>(reg.view<scn::ui_root>().front()).size;
	std::size_t seen = 0;
	for (const auto [element, rect] : reg.view<const scn::ui_rect>().each()) {
		const glm::vec2 centre = (rect.min + rect.max) * 0.5f;
		if (centre.x < 0.f || centre.y < 0.f || centre.x > units.x || centre.y > units.y) continue;
		const glm::vec2 half = (rect.max - rect.min) * 0.5f;
		const glm::vec4 clip = clip_from_world * scn::ui_element_matrix(rect) * glm::vec4(half.x, -half.y, 0.f, 1.f);
		BOOST_TEST((std::abs(clip.x) <= clip.w && std::abs(clip.y) <= clip.w && std::abs(clip.z) <= clip.w));
		++seen;
	}
	BOOST_TEST(seen > 10u);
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
	BOOST_TEST(text_of(hud_node("selected_name")) == "Ничего не выбрано");
	click(card(2));
	BOOST_TEST(text_of(hud_node("selected_name")) == text_of(hud_node("name", card(2))));
	BOOST_TEST(text_of(hud_node("selected_name")).ends_with("№3"));
}

BOOST_AUTO_TEST_CASE(TheDialog_SpeaksOfTheScene_NotInTheKitsPlaceholders)
{
	open({ 1920, 1080 }, 1.f);
	click(hud_node("open_dialog"));
	BOOST_REQUIRE(dialog_open());
	const entt::entity dialog = sandbox::open_dialog_of(state_of("hud"));
	BOOST_TEST(text_of(hud_node("title", dialog)) == "Выбор карты · Card");
	BOOST_TEST(text_of(hud_node("body", dialog)).find('\n') != std::string::npos);
	BOOST_TEST(text_of(hud_node("label", hud_node("ok", dialog))) == "Да · OK");
	BOOST_TEST(text_of(hud_node("label", hud_node("cancel", dialog))) == "Отмена · Cancel");
}

BOOST_AUTO_TEST_CASE(TheChosenCard_StaysMarkedUnderADialogAndAcrossAScroll)
{
	open({ 1920, 1080 }, 1.f);
	auto& reg = state_of("hud");
	const auto color_of = [&](entt::entity e) { return reg.get<scn::ui_image>(e).color; };
	const glm::vec4 placeholder = color_of(hud_node("selected_art"));
	BOOST_TEST((placeholder != glm::vec4{ 1.f }));
	const glm::vec4 plain = color_of(card(2));

	click(card(2));
	BOOST_TEST((color_of(hud_node("selected_art")) == glm::vec4{ 1.f }));
	BOOST_TEST((color_of(card(2)) == sandbox::k_selected_card_color));

	click(hud_node("open_dialog"));
	BOOST_REQUIRE(dialog_open());
	BOOST_TEST((color_of(card(2)) == sandbox::k_selected_card_color));
	click(hud_node("cancel", sandbox::open_dialog_of(reg)));

	const auto wheel = [&](float notches) {
		move_to(middle(hud_node("cards")));
		frames(2);
		for (int i = 0; i < 20; ++i) {
			send(core::inp::scroll_move_event{ glm::vec2{ 0.f, notches } });
			frames(1);
		}
	};
	wheel(-1.f);
	for (const auto [e, item] : reg.view<const scn::ui_item>().each()) BOOST_TEST((color_of(e) != sandbox::k_selected_card_color), item.index);
	wheel(1.f);
	BOOST_TEST((color_of(card(2)) == sandbox::k_selected_card_color));
	click(card(0));
	BOOST_TEST((color_of(card(2)) == plain));
}

BOOST_AUTO_TEST_CASE(TheDialog_OpensFromItsButton_KeepsThePointer_AndCloses)
{
	open({ 1920, 1080 }, 1.5f);
	click(hud_node("open_dialog"));
	BOOST_REQUIRE(dialog_open());
	const entt::entity dialog = sandbox::open_dialog_of(state_of("hud"));

	const std::string before = text_of(hud_node("selected_name"));
	click(card(0));
	BOOST_TEST(text_of(hud_node("selected_name")) == before);
	BOOST_TEST(dialog_open());

	click(hud_node("cancel", dialog));
	BOOST_TEST(!dialog_open());

	click(card(0));
	BOOST_TEST(text_of(hud_node("selected_name")).ends_with("№1"));
}

// What a module reload in Play leaves: the world with its entities, the ctx empty.
BOOST_AUTO_TEST_CASE(TheDialog_ClosesAfterTheStateOfTheSceneIsLost)
{
	open({ 1920, 1080 }, 1.f);
	click(card(2));
	const std::string selected = text_of(hud_node("selected_name"));
	click(hud_node("open_dialog"));
	BOOST_REQUIRE(dialog_open());

	state_of("hud").ctx().erase<sandbox::ui_scene_state>();
	frames(k_settle_frames);
	BOOST_TEST(text_of(hud_node("selected_name")) == selected);
	click(hud_node("cancel", sandbox::open_dialog_of(state_of("hud"))));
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

namespace
{
	struct ui_skills_fixture : ui_scene_input_fixture
	{
		ui_skills_fixture()
		{
			level_path = "levels/ui_skills.desc";
			open({ 1920, 1080 }, 1.f);
		}

		const scn::ui_scroll_area& area() { return state_of("hud").get<scn::ui_scroll_area>(hud_node("tree")); }

		void check_joins(std::string_view from, std::string_view to)
		{
			const entt::entity tree = hud_node("tree");
			const entt::entity link = hud_node(std::string(from) + ">" + std::string(to), tree);
			const auto& points = state_of("hud").get<scn::ui_line>(link).points;
			BOOST_REQUIRE_EQUAL(points.size(), 2u);
			const glm::vec2 corner = rect_of(link).min;
			BOOST_TEST((corner + points[0] == (rect_of(hud_node(from, tree)).min + rect_of(hud_node(from, tree)).max) * 0.5f));
			BOOST_TEST((corner + points[1] == (rect_of(hud_node(to, tree)).min + rect_of(hud_node(to, tree)).max) * 0.5f));
		}
	};
}

BOOST_FIXTURE_TEST_SUITE(UiSandboxSkillTreeTests, ui_skills_fixture)

BOOST_AUTO_TEST_CASE(TheLines_JoinTheirSkills_AlsoAfterAScroll_AndAClickBringsASkillToTheMiddle)
{
	check_joins("hunting", "archery");
	const std::vector<glm::vec2> before = state_of("hud").get<scn::ui_line>(hud_node("hunting>archery", hud_node("tree"))).points;

	move_to({ 960.f, 540.f });
	frames(2);
	send(core::inp::scroll_move_event{ glm::vec2{ 0.f, -1.f } });
	frames(k_settle_frames);
	BOOST_TEST(area().offset.y > 0.f);
	check_joins("hunting", "archery");
	// The ends move with the content: nothing to write again.
	BOOST_TEST((state_of("hud").get<scn::ui_line>(hud_node("hunting>archery", hud_node("tree"))).points == before));

	click(hud_node("tracking", hud_node("tree")));
	BOOST_TEST(area().offset.x > 0.f);
	check_joins("tracking", "riding");
}

BOOST_AUTO_TEST_SUITE_END()

namespace
{
	struct ui_room_fixture : ui_scene_input_fixture
	{
		ui_room_fixture()
		{
			level_path = "levels/ui_room.desc";
			open({ 1920, 1080 }, 1.f);
		}

		std::string card_text(int index) { return text_of(hud_node("name", card(index))); }
	};
}

BOOST_FIXTURE_TEST_SUITE(UiSandboxRoomTests, ui_room_fixture)

BOOST_AUTO_TEST_CASE(TheWholeMonitor_IsInTheWindowAboveTheHudBar)
{
	const float bar_top = rect_of(hud_node("bar")).min.y * scale;
	const glm::vec2 size = state_of("monitor").get<scn::ui_root>(state_of("monitor").view<scn::ui_root>().front()).size;
	for (const glm::vec2 corner : { glm::vec2{ 0.f }, glm::vec2{ size.x, 0.f }, glm::vec2{ 0.f, size.y }, size }) {
		const glm::vec2 at = on_monitor(corner);
		BOOST_TEST_CONTEXT("corner " << corner.x << " " << corner.y << " at " << at.x << " " << at.y) {
			BOOST_TEST((at.x >= 0.f && at.x <= window.x && at.y >= 0.f && at.y < bar_top));
		}
	}
}

BOOST_AUTO_TEST_CASE(APressOnTheMonitorsSlot_PutsTheCardChosenInTheHudThere)
{
	const std::string empty = name_on_monitor("slot");
	click_at(on_monitor_node("slot"));
	BOOST_TEST(name_on_monitor("slot") == empty);

	click(card(2));
	BOOST_TEST(name_on_monitor("slot") == empty);
	click_at(on_monitor_node("slot"));
	BOOST_TEST(name_on_monitor("slot") == card_text(2));

	click(card(3));
	click_at(on_monitor_node("slot"));
	BOOST_TEST(name_on_monitor("slot") == card_text(3));
}

BOOST_AUTO_TEST_CASE(ACardDraggedOnTheMonitor_FollowsTheCursor_GoesIntoTheSlot_AndReturnsHome)
{
	const scn::ui_rect home = monitor_rect("hand_1");
	const scn::ui_rect slot = monitor_rect("slot");
	const glm::vec2 to_slot = (slot.min + slot.max - home.min - home.max) * 0.5f;

	const auto order = [this] {
		return state_of("monitor").get<scn::children_component>(monitor_node("layout")).children;
	};
	const std::vector<entt::entity> before = order();
	drag(on_monitor_node("hand_1"), on_monitor_node("slot"), false);
	BOOST_CHECK(order().back() == monitor_node("hand_1"));
	const glm::vec2 moved = monitor_rect("hand_1").min - home.min;
	BOOST_TEST(moved.x == to_slot.x, boost::test_tools::tolerance(0.02f));
	BOOST_TEST(std::abs(moved.y - to_slot.y) < 2.f);

	left(KEY_ACTION::UP);
	frames(k_settle_frames);
	BOOST_TEST(name_on_monitor("slot") == name_on_monitor("hand_1"));
	BOOST_TEST((monitor_rect("hand_1").min == home.min));
	BOOST_CHECK(order() == before);
}

BOOST_AUTO_TEST_CASE(ACardDroppedBesideTheSlot_ReturnsHome_AndTheSlotStays)
{
	const std::string empty = name_on_monitor("slot");
	const scn::ui_rect home = monitor_rect("hand_0");
	drag(on_monitor_node("hand_0"), on_monitor({ 512.f, 500.f }));
	BOOST_TEST(name_on_monitor("slot") == empty);
	BOOST_TEST((monitor_rect("hand_0").min == home.min));
}

BOOST_AUTO_TEST_CASE(TheHudOverTheMonitor_TakesTheCursor)
{
	const std::string empty = name_on_monitor("slot");
	click(card(2));
	auto& reg = state_of("hud");
	reg.patch<scn::ui_anchor>(hud_node("bar"), [](scn::ui_anchor& anchor) { anchor.offset_min.y = -960.f; });
	frames(k_settle_frames);

	click_at(on_monitor_node("slot"));
	BOOST_TEST(name_on_monitor("slot") == empty);
}

BOOST_AUTO_TEST_CASE(UnderAHudDialog_TheMonitorHearsNothing)
{
	const std::string empty = name_on_monitor("slot");
	const scn::ui_rect home = monitor_rect("hand_0");
	click(card(2));
	click(hud_node("open_dialog"));
	BOOST_REQUIRE(dialog_open());

	click_at(on_monitor_node("slot"));
	drag(on_monitor_node("hand_0"), on_monitor_node("slot"), false);
	BOOST_TEST((monitor_rect("hand_0").min == home.min));
	left(KEY_ACTION::UP);
	frames(k_settle_frames);
	BOOST_TEST(name_on_monitor("slot") == empty);

	click(hud_node("cancel"));
	BOOST_REQUIRE(!dialog_open());
	click_at(on_monitor_node("slot"));
	BOOST_TEST(name_on_monitor("slot") == card_text(2));
}

BOOST_AUTO_TEST_SUITE_END()
