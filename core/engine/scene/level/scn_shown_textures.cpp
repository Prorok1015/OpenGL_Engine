#include "scn_shown_textures.h"
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_display_source.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_material_desc.h>
#include <snk/scene/scn_model.h>
#include <snk/common/mem_allocator.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/render/shader/rnd_shader_object_params.h>
#include <snk/render/texture/rnd_render_targets.h>
#include <snk/render/texture/rnd_texture_manager.h>

#include <entt/entt.hpp>

#include <algorithm>
#include <cstddef>
#include <format>
#include <optional>
#include <string>

namespace
{
	using scn::detail::shown_texture;

	// Pixels and uv both start at the bottom left. A target without a desc is as large as the view.
	glm::vec4 region_of(const scn::camera_component& camera, rnd::texture_id texture, const rnd::texture_manager& textures)
	{
		if (!rnd::render_targets::sized_by_desc(camera.color_targets[0]) || !textures.is_described_target(texture)) {
			return rnd::whole_uv_rect;
		}
		const auto& extent = textures.info(texture).data.extent;
		const glm::vec2 size{ static_cast<float>(extent.width), static_cast<float>(extent.height) };
		const glm::ivec4 viewport = camera.m_viewport;
		return { static_cast<float>(viewport.x) / size.x, static_cast<float>(viewport.y) / size.y,
			static_cast<float>(viewport.z) / size.x, static_cast<float>(viewport.w) / size.y };
	}

	// Fills `out` from the camera, or says why it shows nothing.
	std::string show_camera(shown_texture& out, const scn::world_display& display, const scn::display_source& source, rnd::texture_manager& textures)
	{
		if (source.camera == entt::null) {
			return source.problem;
		}
		const auto& camera = source.world->state().get<scn::camera_component>(source.camera);
		if (rnd::targets_backbuffer(camera.color_targets)) {
			return std::string{ scn::k_display_of_window_camera };
		}
		if (camera.m_viewport.size.x < 1 || camera.m_viewport.size.y < 1) {
			return std::string{ "its camera has no viewport, so it draws nothing" };
		}
		out.target = &camera.color_targets[0];
		out.texture = textures.reserve(*out.target);
		out.uv_rect = display.uv_rect ? *display.uv_rect : region_of(camera, out.texture, textures);
		return source.problem;
	}

	std::string shader_problem_of(const entt::registry& reg, entt::entity entity, const rnd::shader_object_params& reads)
	{
		const auto* material = reg.try_get<scn::material_desc_component>(entity);
		const auto desc = material ? material->mlt_desc.get() : nullptr;
		const auto shader = desc && desc->shader.is_ready() ? desc->shader.get() : nullptr;
		if (!shader) {
			return {};
		}
		return rnd::per_draw_texture_problem(*desc, *shader, reads).value_or(std::string{});
	}
}

rnd::texture_id scn::detail::empty_slot(rnd::texture_manager& textures)
{
	static const res::tag nothing(res::tag::memory, "__no_display");
	return textures.reserve(nothing);
}

std::pmr::vector<scn::detail::shown_texture> scn::detail::collect_shown_textures(context_manager& contexts, rnd::texture_manager& textures,
	const rnd::shader_object_params* reads, std::vector<view_row>& rows)
{
	std::pmr::vector<shown_texture> shown(ds::frame_allocator());
	std::size_t count = 0;
	contexts.for_each([&](world_context& world) {
		if (world.extract()) count += world.state().view<world_display>().size();
	});
	if (count == 0) {
		return shown;
	}
	shown.reserve(count);
	contexts.for_each_set([&](context_set& set) {
		set.for_each([&](world_context& world) {
			if (!world.extract()) return;
			auto& reg = world.state();
			for (auto [entity, display] : reg.view<world_display>().each()) {
				if (display.output != display_output::object) continue;
				shown_texture& out = shown.emplace_back();
				out.world = &world;
				out.entity = entity;
				out.texture = empty_slot(textures);
				const auto say = [&](const std::string& problem) {
					if (!problem.empty()) rows.push_back({ &world, std::format("{}: {}", display_name(world, entity), problem) });
				};
				say(show_camera(out, display, find_display_source(set, world, entity, display), textures));
				if (reads) say(shader_problem_of(reg, entity, *reads));
			}
		});
	});
	return shown;
}

const scn::detail::shown_texture* scn::detail::find_shown(const std::pmr::vector<shown_texture>& shown, const world_context& world, entt::entity entity)
{
	const auto found = std::ranges::find_if(shown, [&](const shown_texture& known) { return known.entity == entity && known.world == &world; });
	return found == shown.end() ? nullptr : &*found;
}
