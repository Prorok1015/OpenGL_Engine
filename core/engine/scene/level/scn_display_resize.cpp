#include <snk/scene/level/scn_display_resize.h>
#include "scn_view_rows.h"
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_camera_marks.h>
#include <snk/scene/level/scn_display_fit.h>
#include <snk/scene/level/scn_display_source.h>
#include <snk/scene/level/scn_main_view.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/level/scn_world_display.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/render/texture/rnd_render_targets.h>
#include <snk/common/mem_allocator.h>

#include <algorithm>
#include <cmath>
#include <format>
#include <iterator>
#include <memory_resource>
#include <utility>

namespace
{
	bool is_positive(float value)
	{
		return std::isfinite(value) && value > 0.f;
	}

	// The views of a registry walk backwards, and "the first wins" has to be the same every frame.
	std::pmr::vector<entt::entity> screen_displays(const entt::registry& reg)
	{
		std::pmr::vector<entt::entity> out(ds::frame_allocator());
		const auto* fits = reg.storage<scn::display_fit>();
		if (!fits || fits->empty()) return out;
		out.reserve(fits->size());
		for (const entt::entity entity : reg.view<const scn::world_display, const scn::display_fit>(entt::exclude<scn::hidden_component>)) {
			if (reg.get<scn::world_display>(entity).output == scn::display_output::screen) out.push_back(entity);
		}
		std::ranges::sort(out, {}, [](entt::entity entity) { return entt::to_entity(entity); });
		return out;
	}

	// An embedded world draws into a memory:// target of its own (#1785), whatever its tag says; a target the host gave
	// stays as it is.
	bool is_shared_target(scn::context_manager& contexts, const scn::context_set& holder, const scn::world_context& world, const res::tag& target)
	{
		const bool in_memory = target.protocol() == res::tag::memory;
		const bool own = in_memory && holder.is_embedded(world.get_name());
		std::size_t cameras = 0;
		contexts.for_each_set([&](scn::context_set& set) {
			set.for_each([&](scn::world_context& other) {
				if (!other.extract() || (own && &other != &world)) return;
				const bool other_own = in_memory && set.is_embedded(other.get_name());
				const auto& reg = other.state();
				for (auto [entity, camera] : reg.view<const scn::camera_component>().each()) {
					const bool of_the_host = reg.any_of<scn::window_camera, scn::tool_camera>(entity);
					if ((own && of_the_host) || (!own && other_own && !of_the_host)) continue;
					if (!camera.color_targets.empty() && camera.color_targets[0] == target) ++cameras;
				}
			});
		});
		return cameras > 1;
	}

	void size_world(entt::registry& reg, entt::entity camera, glm::ivec2 pixels, float scale)
	{
		if (reg.get<scn::camera_component>(camera).m_viewport.size != pixels) {
			reg.patch<scn::camera_component>(camera, [&](scn::camera_component& shown) { shown.m_viewport.size = pixels; });
		}
		const glm::vec2 units = scn::ui_root_size_for(pixels, scale);
		bool laid_out = false;
		for (const entt::entity root : reg.view<scn::ui_root>()) {
			laid_out = true;
			if (reg.get<scn::ui_root>(root).size != units) {
				reg.patch<scn::ui_root>(root, [&](scn::ui_root& layout) { layout.size = units; });
			}
		}
		// An authored rect covers the layout (UI_SURFACES 4.2), so it follows the layout's size.
		const auto* view = reg.try_get<scn::camera_pipeline>(camera);
		const scn::ortho_rect covers{ 0.f, units.x, 0.f, units.y };
		if (laid_out && view && view->rect && *view->rect != covers) {
			reg.patch<scn::camera_pipeline>(camera, [&](scn::camera_pipeline& drawn) { drawn.rect = covers; });
		}
	}

	void resize_set(scn::context_manager& contexts, scn::context_set& set, const glm::ivec2& backbuffer_size)
	{
		const scn::main_view main = scn::find_main_view(set, backbuffer_size);
		std::pmr::vector<const scn::world_context*> resized(ds::frame_allocator());
		std::size_t worlds = 0;
		set.for_each([&](scn::world_context&) { ++worlds; });
		resized.reserve(worlds);
		set.for_each([&](scn::world_context& world) {
			if (!world.extract()) return;
			auto& reg = world.state();
			const auto displays = screen_displays(reg);
			std::pmr::vector<std::string> rows(ds::frame_allocator());
			// At most two of each display.
			rows.reserve(displays.size() * 2);
			for (const entt::entity entity : displays) {
				const auto& display = reg.get<scn::world_display>(entity);
				const auto& fit = reg.get<scn::display_fit>(entity);
				const auto say = [&](std::string_view problem) {
					rows.push_back(std::format("{}: {}", scn::detail::display_text(world, entity), problem));
				};
				if (!is_positive(fit.reference_height) || !is_positive(fit.player_scale)) {
					say("reference_height and player_scale must be above zero, the default stands in");
				}
				if (fit.mode != scn::display_fit_mode::resize || !main.world) continue;
				const scn::display_source source = scn::find_display_source(set, world, entity, display);
				if (!source.world || source.camera == entt::null) continue;
				if (std::ranges::find(resized, source.world) != resized.end()) {
					say(std::format("another display already resizes world '{}', the first one wins", source.world->get_name()));
					continue;
				}
				resized.push_back(source.world);

				auto& shown = source.world->state();
				const res::tag& target = shown.get<scn::camera_component>(source.camera).color_targets[0];
				if (rnd::render_targets::sized_by_desc(target)) {
					say(std::format("it cannot resize: the target '{}' has a size of its own", target.view()));
					continue;
				}
				if (is_shared_target(contexts, set, *source.world, target)) {
					say(std::format("it cannot resize: other cameras draw into the target '{}' too", target.view()));
					continue;
				}
				const float scale = scn::display_scale(&fit, static_cast<float>(main.view.viewport.w), set.system_ui_scale());
				const glm::ivec4 rect = scn::display_rect(display.anchors.value_or(scn::display_anchors{}),
					{ main.view.viewport.z, main.view.viewport.w }, scale);
				if (rect.z <= 0 || rect.w <= 0) continue;
				size_world(shown, source.camera, { rect.z, rect.w }, scale);
			}
			auto* known = reg.ctx().find<scn::display_fit_problems>();
			if (!known && !rows.empty()) known = &reg.ctx().emplace<scn::display_fit_problems>();
			if (known) known->rows.assign(std::make_move_iterator(rows.begin()), std::make_move_iterator(rows.end()));
		});
	}
}

float scn::system_ui_scale(float configured, float monitor)
{
	if (is_positive(configured)) return configured;
	return is_positive(monitor) ? std::min(monitor, k_max_monitor_ui_scale) : 1.f;
}

float scn::display_scale(const display_fit* fit, float frame_height, float system_scale)
{
	const display_fit given = fit ? *fit : display_fit{};
	const display_fit plain{};
	const float player = is_positive(given.player_scale) ? given.player_scale : plain.player_scale;
	const bool scaled = given.mode == display_fit_mode::resize && given.system_scale;
	return ui_scale(frame_height, is_positive(given.reference_height) ? given.reference_height : plain.reference_height,
		scaled ? player * system_scale : player);
}

void scn::resize_displays(context_manager& contexts, const glm::ivec2& backbuffer_size)
{
	contexts.for_each_set([&](context_set& set) { resize_set(contexts, set, backbuffer_size); });
}
