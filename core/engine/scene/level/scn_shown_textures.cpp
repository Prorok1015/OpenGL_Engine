#include "scn_shown_textures.h"
#include "scn_own_targets.h"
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
	std::optional<std::string> show_camera(shown_texture& out, const scn::world_display& display, const scn::display_source& source,
		const scn::detail::own_targets& targets, const std::pmr::vector<scn::detail::texture_view>& views, rnd::texture_manager& textures)
	{
		if (source.camera == entt::null || scn::detail::is_left_out(views, *source.world, source.camera)) {
			return source.problem;
		}
		const auto& camera = source.world->state().get<scn::camera_component>(source.camera);
		if (camera.m_viewport.size.x < 1 || camera.m_viewport.size.y < 1) {
			return std::string{ "its camera has no viewport, so it draws nothing" };
		}
		out.target = &targets.of(source.world->state(), source.camera, camera.color_targets[0]);
		out.texture = textures.reserve(*out.target);
		out.uv_rect = display.uv_rect ? *display.uv_rect : region_of(camera, out.texture, textures);
		return source.problem;
	}
}

const std::string& scn::detail::display_shader_problems::of(const material_desc_component& material, const rnd::shader_object_params& reads)
{
	static const std::string none;
	if (const std::uint64_t generation = reads.generation(); generation != m_generation) {
		m_known.clear();
		m_generation = generation;
	}
	const std::shared_ptr<const rnd::material_desc> desc = material.mlt_desc.get();
	const std::shared_ptr<const rnd::shader_desc> shader = desc && desc->shader.is_ready() ? desc->shader.get() : nullptr;
	if (!shader) {
		return none;
	}
	const auto found = std::ranges::find_if(m_known, [&](const known& entry) {
		return entry.defines == desc->defines && entry.shader.lock() == shader;
	});
	if (found != m_known.end()) {
		return found->problem;
	}
	std::erase_if(m_known, [](const known& entry) { return entry.shader.expired(); });
	return m_known.emplace_back(known{ shader, desc->defines, rnd::per_draw_texture_problem(*desc, *shader, reads).value_or(std::string{}) }).problem;
}

rnd::texture_id scn::detail::empty_slot(rnd::texture_manager& textures)
{
	static const res::tag nothing(res::tag::memory, "__no_display");
	return textures.reserve(nothing);
}

std::pmr::vector<scn::detail::shown_texture> scn::detail::collect_shown_textures(context_manager& contexts, rnd::texture_manager& textures,
	const own_targets& targets, const std::pmr::vector<texture_view>& views, const rnd::shader_object_params* reads, display_shader_problems& shaders,
	std::vector<view_row>& rows)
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
			const auto first = static_cast<std::ptrdiff_t>(shown.size());
			for (auto [entity, display] : reg.view<world_display>(entt::exclude<hidden_component>).each()) {
				shown_texture& out = shown.emplace_back();
				out.set = &set;
				out.world = &world;
				out.entity = entity;
				out.display = &display;
				out.texture = empty_slot(textures);
				const auto say = [&](std::string_view problem) {
					if (!problem.empty()) rows.push_back({ &world, std::format("{}: {}", display_text(world, entity), problem) });
				};
				if (const auto problem = show_camera(out, display, find_display_source(set, world, entity, display), targets, views, textures)) {
					say(*problem);
				}
				if (const auto* material = reads && display.output == display_output::object ? reg.try_get<material_desc_component>(entity) : nullptr) {
					say(shaders.of(*material, *reads));
				}
			}
			// A storage's own order changes when another display goes.
			std::ranges::sort(shown.begin() + first, shown.end(), {}, [](const shown_texture& known) { return entt::to_entity(known.entity); });
		});
	});
	return shown;
}

const scn::detail::shown_texture* scn::detail::find_shown(const std::pmr::vector<shown_texture>& shown, const world_context& world, entt::entity entity)
{
	const auto found = std::ranges::find_if(shown, [&](const shown_texture& known) {
		return known.entity == entity && known.world == &world && known.display->output == display_output::object;
	});
	return found == shown.end() ? nullptr : &*found;
}
