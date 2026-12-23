#include <snk/scene/level/scn_display_source.h>
#include <snk/scene/level/scn_camera_marks.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/render/rnd_render_packet.hpp>

#include <cstddef>
#include <format>
#include <string_view>

namespace
{
	struct camera_choice
	{
		entt::entity first_with_texture = entt::null;
		std::size_t cameras = 0;
	};

	constexpr std::string_view k_window_camera = "its camera draws into the window, not into a texture: give the camera a color target";

	bool draws_into_window(const entt::registry& reg, entt::entity camera)
	{
		return reg.all_of<scn::window_camera>(camera) || rnd::targets_backbuffer(reg.get<scn::camera_component>(camera).color_targets);
	}

	// A storage walks its entities backwards, so the lowest index is looked for.
	camera_choice choose_camera(const entt::registry& reg)
	{
		camera_choice out;
		for (const entt::entity entity : reg.view<const scn::camera_component>()) {
			if (reg.all_of<scn::tool_camera>(entity)) {
				continue;
			}
			++out.cameras;
			if (draws_into_window(reg, entity)) {
				continue;
			}
			if (out.first_with_texture == entt::null || entt::to_entity(entity) < entt::to_entity(out.first_with_texture)) {
				out.first_with_texture = entity;
			}
		}
		return out;
	}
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
		if (named == entt::null || !reg.all_of<camera_component>(named) || reg.all_of<tool_camera>(named)) {
			out.problem = std::format("the node it names in world '{}' is no camera", out.world->get_name());
		} else if (draws_into_window(reg, named)) {
			out.problem = std::string{ k_window_camera };
		} else {
			out.camera = named;
		}
		return out;
	}

	const camera_choice choice = choose_camera(reg);
	out.camera = choice.first_with_texture;
	// Every camera counts, those of the window too: with two of them nobody said which was meant.
	if (choice.cameras > 1) {
		out.problem = std::format("world '{}' has {} cameras: name the one to show in \"camera\"", out.world->get_name(), choice.cameras);
	} else if (choice.cameras == 0) {
		out.problem = std::format("world '{}' has no camera", out.world->get_name());
	} else if (out.camera == entt::null) {
		out.problem = std::string{ k_window_camera };
	}
	return out;
}
