#pragma once
// The sandbox's UI scene (projects/sandbox/res/levels/ui_scene.desc, #1638) in a test: the engine as the fixtures make it,
// with engine:// mounted, the scene's system registered as its module does, and the level loaded at a window size.

#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include "ui_scene.h"
#include <snk/ecs/ecs_system.h>
#include <snk/scene/level/scn_camera_marks.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_display_fit.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_model.h>

#include <string_view>

namespace test_util
{
	struct ui_scene_fixture : null_engine_fixture
	{
		explicit ui_scene_fixture(fixture_window window = fixture_window::null)
			: null_engine_fixture(true, [](res::resource_system& resources) {
				mount_dir(resources.registrate_resolver<ram_resolver>(res::tag::engine), SNK_CORE_RES_DIR, res::tag::engine);
			}, {}, window)
		{
			storage.require<ecs::system_factory>().register_system<&sandbox::ui_scene_system>(sandbox::k_ui_scene_system,
				{ .phase = ecs::phase::post_update, .after = { "scn::ui_grid" }, .before = { "scn::ui_layout" } });
		}

		void load_scene(glm::ivec2 size, float player_scale, const res::tag& target = {})
		{
			auto& levels = storage.require<scn::context_manager>();
			BOOST_REQUIRE(levels.load_level(res::tag::make("levels/ui_scene.desc")));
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
}
