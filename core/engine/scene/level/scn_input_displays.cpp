#include <snk/scene/level/scn_input_displays.h>
#include "scn_view_rows.h"
#include "../scn_ui_rects.h"
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_display_fit.h>
#include <snk/scene/level/scn_display_input.h>
#include <snk/scene/level/scn_display_resize.h>
#include <snk/scene/level/scn_display_source.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/level/scn_world_display.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_model.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/render/texture/rnd_render_targets.h>

#include <entt/entt.hpp>

#include <algorithm>
#include <cstddef>
#include <format>

namespace
{
	// An authored uv_rect shows a part of the whole texture, v up; without one the display shows the camera's viewport.
	void map_to_viewport(scn::input_display& out, const scn::world_display& display, const scn::camera_component& camera,
		const scn::target_size_fn& target_size)
	{
		const glm::vec2 viewport{ camera.m_viewport.size };
		if (!display.uv_rect) {
			out.origin = glm::vec2{ 0.f };
			out.extent = viewport;
			return;
		}
		glm::vec2 texture = viewport;
		glm::vec2 corner{ 0.f };
		if (rnd::render_targets::sized_by_desc(camera.color_targets[0])) {
			if (const auto size = target_size ? target_size(camera.color_targets[0]) : std::nullopt) {
				texture = glm::vec2{ *size };
				corner = glm::vec2{ camera.m_viewport.lefttop };
			}
		}
		const glm::vec4 uv = *display.uv_rect;
		out.origin = { uv.x * texture.x - corner.x, viewport.y - ((uv.y + uv.w) * texture.y - corner.y) };
		out.extent = { uv.z * texture.x, uv.w * texture.y };
	}
}

std::size_t scn::count_input_displays(context_set& set)
{
	std::size_t count = 0;
	set.for_each([&count](world_context& world) {
		count += world.state().view<const display_input>().size();
	});
	return count;
}

void scn::collect_input_displays(context_set& set, const glm::ivec2& main_view_size, const target_size_fn& target_size,
	std::pmr::vector<input_display>& out)
{
	set.for_each([&](world_context& holder) {
		if (!holder.extract()) return;
		auto& reg = holder.state();
		const auto first = static_cast<std::ptrdiff_t>(out.size());
		if (auto* problems = reg.ctx().find<display_input_problems>()) problems->rows.clear();
		for (auto [entity, display, input] : reg.view<const world_display, const display_input>(entt::exclude<hidden_component>).each()) {
			if (display.output != display_output::screen) continue;
			const bool pointer = input.mode == display_input_mode::pointer;
			if (!pointer && !input.modal_to_world) continue;
			const display_source source = find_display_source(set, holder, entity, display);
			if (!source.world || source.camera == entt::null || !source.world->extract()) continue;
			const auto& camera = source.world->state().get<camera_component>(source.camera);
			if (camera.m_viewport.size.x < 1 || camera.m_viewport.size.y < 1) continue;
			input_display& found = out.emplace_back();
			found.world = source.world;
			found.holder = &holder;
			found.entity = entity;
			found.camera = source.camera;
			found.rect = display_rect(display.anchors.value_or(display_anchors{}), main_view_size,
				display_scale(reg.try_get<display_fit>(entity), static_cast<float>(main_view_size.y)));
			found.viewport = camera.m_viewport.size;
			map_to_viewport(found, display, camera, target_size);
			found.z = display.z;
			found.pointer = pointer;
			found.modal = input.modal_to_world;
			// The layout writes its capture regions for one camera: through another one the pointer would miss them.
			auto& shown = source.world->state();
			if (pointer && !shown.view<ui_root>().empty() && detail::walk_ui_world(shown).camera != source.camera) {
				found.pointer = false;
				auto* problems = reg.ctx().find<display_input_problems>();
				if (!problems) problems = &reg.ctx().emplace<display_input_problems>();
				problems->rows.push_back(std::format("{} gets no pointer: it shows another camera than the first of world '{}', "
					"and the layout takes the pointer through that one", detail::display_text(holder, entity), source.world->get_name()));
			}
		}
		// As the overlays of one world are taken: by the index of the entity.
		std::ranges::sort(out.begin() + first, out.end(), {}, [](const input_display& known) { return entt::to_entity(known.entity); });
	});
	// Stable and in place, as rnd::sort_overlays_by_z.
	for (auto it = out.begin(); it != out.end(); ++it) {
		const auto place = std::upper_bound(out.begin(), it, it->z, [](std::int32_t z, const input_display& known) { return z < known.z; });
		if (place != it) std::rotate(place, it, it + 1);
	}
}
