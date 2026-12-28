#include "scn_linear_outputs.h"
#include "scn_own_targets.h"
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/level/scn_world_display.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/scn_material_desc.h>
#include <snk/scene/scn_model.h>
#include <snk/render/rnd_compiled_pipeline.h>
#include <snk/render/rnd_frame_context.h>
#include <snk/render/shader/rnd_material_compiler.h>

#include <entt/entt.hpp>

#include <algorithm>

namespace
{
	const rnd::compiled_pipeline* pipeline_of(const entt::registry& world, entt::entity camera, const rnd::frame_context& context)
	{
		const auto* own = world.try_get<scn::camera_pipeline>(camera);
		return context.built_pipeline(own ? own->pipeline : res::tag::null);
	}

	bool is_linear(const rnd::compiled_pipeline* pipeline)
	{
		return pipeline && pipeline->color == rnd::pipeline_color::linear;
	}

	bool encodes(const rnd::compiled_pipeline* pipeline)
	{
		return is_linear(pipeline) && std::ranges::any_of(pipeline->passes, [](const rnd::compiled_pipeline_pass& pass) {
			return pass.enabled && pass.pass.encodes.value_or(false);
		});
	}

	// Whether the mesh of the display takes the picture for sRGB colours: of linear ones it then reads the same.
	bool reads_colors(const scn::detail::shown_texture& display)
	{
		if (display.display->output != scn::display_output::object) return false;
		const auto* material = display.world->state().try_get<scn::material_desc_component>(display.entity);
		const auto desc = material ? material->mlt_desc.get() : nullptr;
		const auto shader = desc && desc->shader.is_ready() ? desc->shader.get() : nullptr;
		return shader && rnd::reads_diffuse_as_color(*desc, *shader);
	}
}

void scn::detail::mark_linear_outputs(std::pmr::vector<texture_view>& views, const std::pmr::vector<shown_texture>& shown,
	const rnd::frame_context& context)
{
	if (!context.built_pipeline || shown.empty()) return;
	const auto draws_linear = [&](const texture_view& view) {
		return view.target && is_own_target(*view.target) && encodes(pipeline_of(view.world->state(), view.entity, context));
	};
	const auto is_read_linear = [&](const shown_texture& display) {
		const entt::registry& reader = display.world->state();
		return reads_colors(display) && std::ranges::all_of(reader.view<const camera_component>(), [&](entt::entity camera) {
			return is_linear(pipeline_of(reader, camera, context));
		});
	};
	for (texture_view& view : views) {
		if (!draws_linear(view)) continue;
		const auto is_of_the_target = [&view](const auto& other) { return other.target && *other.target == *view.target; };
		view.linear_output = std::ranges::any_of(shown, is_of_the_target)
			&& std::ranges::all_of(shown, [&](const shown_texture& display) { return !is_of_the_target(display) || is_read_linear(display); })
			// The layers of one picture are of one kind.
			&& std::ranges::all_of(views, [&](const texture_view& other) { return !is_of_the_target(other) || draws_linear(other); });
	}
}
