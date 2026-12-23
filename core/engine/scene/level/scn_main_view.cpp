#include <snk/scene/level/scn_main_view.h>
#include <snk/scene/level/scn_camera_marks.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/render/rnd_render_packet.hpp>

bool scn::is_window_camera(const entt::registry& reg, entt::entity camera)
{
	return !reg.all_of<tool_camera>(camera)
		&& (reg.all_of<window_camera>(camera) || rnd::targets_backbuffer(reg.get<camera_component>(camera).color_targets));
}

scn::camera_view scn::find_window_view(const entt::registry& reg, const glm::ivec2& backbuffer_size)
{
	camera_view best;
	for (auto [entity, camera] : reg.view<const camera_component>().each()) {
		if (!is_window_camera(reg, entity)) continue;
		const auto viewport = rnd::effective_camera_viewport(
			camera.m_viewport, rnd::targets_backbuffer(camera.color_targets), backbuffer_size);
		if (viewport && (best.camera == entt::null || camera.layer < best.layer)) {
			best = { entity, *viewport, camera.layer };
		}
	}
	return best;
}

scn::main_view scn::find_main_view(context_set& set, const glm::ivec2& backbuffer_size)
{
	main_view best;
	set.for_each([&](world_context& world) {
		if (!world.extract()) return;
		const camera_view view = find_window_view(world.state(), backbuffer_size);
		if (view.camera != entt::null && (!best.world || view.layer < best.view.layer)) {
			best = { &world, view };
		}
	});
	return best;
}

bool scn::has_window_camera(const context_set& set)
{
	bool found = false;
	set.for_each([&](world_context& world) {
		if (found || !world.extract()) return;
		const entt::registry& reg = world.state();
		for (const entt::entity camera : reg.view<const camera_component>()) {
			found = found || is_window_camera(reg, camera);
		}
	});
	return found;
}
