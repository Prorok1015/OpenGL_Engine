#pragma once
// The sandbox's UI scene (projects/sandbox/res/levels/ui_scene.desc, #1638) in a test: the engine as the fixtures make it,
// with engine:// mounted, the scene's system registered as its module does, and the level loaded at a window size.

#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include "ui_scene.h"
#include <snk/common/eng_frame_metrics.h>
#include <snk/ecs/ecs_system.h>
#include <snk/input/inp_ecs_input_manager.h>
#include <snk/input/inp_events.hpp>
#include <snk/input/inp_input_router.h>
#include <snk/scene/level/scn_camera_marks.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_display_fit.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_text.h>
#include <snk/scene/ui/scn_ui_grid.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/scene/ui/scn_ui_pointer.h>
#include <glm/gtc/matrix_transform.hpp>

#include <memory>
#include <string>
#include <string_view>

namespace test_util
{
	struct ui_scene_fixture : null_engine_fixture
	{
		// `measured`: with the frame metrics, and without the validation of the driver calls, which would be measured too.
		explicit ui_scene_fixture(fixture_window window = fixture_window::null, bool measured = false)
			: null_engine_fixture(!measured, [this, measured](res::resource_system& resources) {
				if (measured) storage.construct<ds::frame_metrics>();
				mount_dir(resources.registrate_resolver<ram_resolver>(res::tag::engine), SNK_CORE_RES_DIR, res::tag::engine);
			}, {}, window)
		{
			sandbox::register_ui_systems(storage.require<ecs::system_factory>());
		}

		// The level with its HUD in the world "hud"; the room adds the world "monitor".
		std::string_view level_path = "levels/ui_scene.desc";

		void load_scene(glm::ivec2 size, float player_scale, const res::tag& target = {})
		{
			auto& levels = storage.require<scn::context_manager>();
			BOOST_REQUIRE(levels.load_level(res::tag::make(level_path)));
			levels.level_set().set_mode(ecs::run_mode::play);
			pump(tasks);
			auto& room = state_of("room");
			const entt::entity lens = room.view<scn::camera_component>().front();
			auto& camera = room.get<scn::camera_component>(lens);
			camera.m_viewport = scn::viewport{ glm::ivec4{ 0, 0, size } };
			if (target.is_valid()) {
				camera.color_targets.push_back(target);
				room.emplace<scn::window_camera>(lens);
			}
			const entt::entity display = room.view<scn::display_fit>().front();
			room.patch<scn::display_fit>(display, [player_scale](scn::display_fit& fit) { fit.player_scale = player_scale; });
		}

		entt::registry& state_of(std::string_view world)
		{
			scn::world_context* found = storage.require<scn::context_manager>().find("level", world);
			BOOST_REQUIRE_MESSAGE(found, "no world " << world);
			return found->state();
		}

		entt::entity hud_node(std::string_view name, entt::entity under = entt::null)
		{
			auto& reg = state_of("hud");
			if (under == entt::null) under = reg.view<scn::world_root_component>().front();
			const entt::entity found = scn::find_node(reg, under, name);
			BOOST_REQUIRE_MESSAGE(found != entt::entity{ entt::null }, "no node " << name);
			return found;
		}
	};

	inline constexpr int k_settle_frames = 8;

	// The scene with input through its screen display, as a player gives it.
	struct ui_scene_input_fixture : ui_scene_fixture
	{
		explicit ui_scene_input_fixture(fixture_window shown = fixture_window::null, bool measured = false)
			: ui_scene_fixture(shown, measured)
			, source(std::make_shared<inp::ecs_input_manager>())
			, router(storage.construct<inp::input_router>(source))
		{}

		void open(glm::ivec2 window_size, float player_scale, const res::tag& target = {})
		{
			window = window_size;
			scale = window_size.y / 1080.f * player_scale;
			load_scene(window_size, player_scale, target);
			frames(k_settle_frames);
		}

		void frames(int count)
		{
			for (int i = 0; i < count; ++i) {
				router.bind_game_view({ "level", "room" }, { 0, 0, window.x, window.y });
				pump(tasks);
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
		void left(core::inp::KEY_ACTION action) { send(core::inp::mouse_click_event{ core::inp::MOUSE_BUTTONS::LEFT, action }); }

		void click(entt::entity e) { click_at(middle(e)); }

		void click_at(glm::vec2 at)
		{
			move_to(at);
			frames(2);
			left(core::inp::KEY_ACTION::DOWN);
			frames(1);
			left(core::inp::KEY_ACTION::UP);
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

		// A point of the room's monitor, in UI units of the world "monitor", as the window pixel that shows it: by the
		// room's camera and the monitor's node as ui_room.desc places them.
		glm::vec2 on_monitor(glm::vec2 units)
		{
			auto& monitor = state_of("monitor");
			const glm::vec2 size = monitor.get<scn::ui_root>(monitor.view<scn::ui_root>().front()).size;
			auto& room = state_of("room");
			const entt::entity screen = scn::find_node(room, room.view<scn::world_root_component>().front(), "screen");
			const entt::entity lens = room.view<scn::camera_component>().front();
			const glm::mat4 projection = glm::perspective(glm::radians(room.get<scn::camera_component>(lens).fov),
				static_cast<float>(window.x) / window.y, 0.1f, 100.f);
			const glm::vec4 clip = projection * glm::inverse(room.get<scn::world_transform>(lens).world)
				* room.get<scn::world_transform>(screen).world
				* glm::vec4{ units.x / size.x - 0.5f, 0.5f - units.y / size.y, 0.f, 1.f };
			const glm::vec2 ndc = glm::vec2{ clip } / clip.w;
			return { (ndc.x + 1.f) * 0.5f * window.x, (1.f - ndc.y) * 0.5f * window.y };
		}

		entt::entity monitor_node(std::string_view name, entt::entity under = entt::null)
		{
			auto& reg = state_of("monitor");
			if (under == entt::null) under = reg.view<scn::world_root_component>().front();
			const entt::entity found = scn::find_node(reg, under, name);
			BOOST_REQUIRE_MESSAGE(found != entt::entity{ entt::null }, "no node " << name);
			return found;
		}

		scn::ui_rect monitor_rect(std::string_view name) { return state_of("monitor").get<scn::ui_rect>(monitor_node(name)); }

		glm::vec2 on_monitor_node(std::string_view name)
		{
			const scn::ui_rect rect = monitor_rect(name);
			return on_monitor((rect.min + rect.max) * 0.5f);
		}

		std::string name_on_monitor(std::string_view node)
		{
			return state_of("monitor").get<scn::text_component>(monitor_node("name", monitor_node(node))).text;
		}

		void drag(glm::vec2 from, glm::vec2 to, bool release = true)
		{
			move_to(from);
			frames(2);
			left(core::inp::KEY_ACTION::DOWN);
			frames(1);
			for (int step = 1; step <= 4; ++step) {
				move_to(glm::mix(from, to, step / 4.f));
				frames(1);
			}
			if (release) left(core::inp::KEY_ACTION::UP);
			frames(k_settle_frames);
		}

		bool dialog_open()
		{
			return sandbox::open_dialog_of(state_of("hud")) != entt::entity{ entt::null };
		}

		std::shared_ptr<inp::ecs_input_manager> source;
		inp::input_router& router;
		glm::ivec2 window{ 0 };
		float scale = 1.f;
	};
}
