#include <snk/scene/level/scn_display_source.h>
#include "scn_view_rows.h"
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/render/rnd_render_packet.hpp>

#include <cstddef>
#include <format>

namespace
{
	struct camera_choice
	{
		entt::entity first_with_texture = entt::null;
		std::size_t cameras = 0;
	};

	// The first made: a world makes its nodes in the order of its file, and a storage walks them backwards.
	camera_choice choose_camera(entt::registry& reg)
	{
		camera_choice out;
		for (auto [entity, camera] : reg.view<scn::camera_component>().each()) {
			++out.cameras;
			if (rnd::targets_backbuffer(camera.color_targets)) {
				continue;
			}
			if (out.first_with_texture == entt::null || entt::to_entity(entity) < entt::to_entity(out.first_with_texture)) {
				out.first_with_texture = entity;
			}
		}
		return out;
	}
}

std::string scn::display_name(const world_context& holder, entt::entity entity)
{
	return std::format("display '{}' of world '{}'", detail::node_path_text(holder.state(), entity), holder.get_name());
}

scn::display_source scn::find_display_source(const context_set& set, const world_context& holder, entt::entity entity, const world_display& display)
{
	display_source out;
	out.world = display.world.empty() ? set.embedded_world_of(holder, entity) : set.find(display.world);
	if (!out.world) {
		out.problem = display.world.empty() ? std::string{ "it names no world and its node has no embedded world" }
			: std::format("there is no world '{}'", display.world);
		return out;
	}

	auto& reg = out.world->state();
	if (!display.camera.empty()) {
		const entt::entity named = node_index::get(reg).find(display.camera);
		if (named != entt::null && reg.all_of<camera_component>(named)) {
			out.camera = named;
		} else {
			out.problem = std::format("the node it names in world '{}' is no camera", out.world->get_name());
		}
		return out;
	}

	const camera_choice choice = choose_camera(reg);
	out.camera = choice.first_with_texture;
	// Every camera counts, those of the window too: in the editor they draw into textures, and it must say the same as the game.
	if (choice.cameras > 1) {
		out.problem = std::format("world '{}' has {} cameras: name the one to show in \"camera\"", out.world->get_name(), choice.cameras);
	} else if (choice.cameras == 0) {
		out.problem = std::format("world '{}' has no camera", out.world->get_name());
	} else if (out.camera == entt::null) {
		out.problem = std::string{ k_display_of_window_camera };
	}
	return out;
}
