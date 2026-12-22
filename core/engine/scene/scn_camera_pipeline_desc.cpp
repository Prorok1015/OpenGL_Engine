#include <snk/scene/scn_camera_pipeline_desc.h>
#include <snk/common/logger/engine_log.h>
#include <entt/entt.hpp>
#include <cmath>

namespace
{
	bool has_area(const scn::ortho_rect& rect)
	{
		return std::isfinite(rect.left) && std::isfinite(rect.right) && std::isfinite(rect.top) && std::isfinite(rect.bottom)
			&& rect.left != rect.right && rect.top != rect.bottom;
	}
}

void scn::assemble_camera_pipeline(entt::registry& reg, entt::entity e, const camera_pipeline_desc& desc, const std::string_view name)
{
	camera_pipeline out;
	if (desc.pipeline.is_valid()) {
		if (desc.pipeline.protocol() == res::tag::default_protocol()) {
			out.pipeline = desc.pipeline;
		} else {
			egLOG_WARN("scene/camera", "'{}': the camera pipeline '{}' is not a res:// tag, the project's default draws", name, desc.pipeline.view());
		}
	}
	out.cull_mask = spatial_mask::from_raw(desc.cull_mask);
	out.refresh = desc.refresh;
	if (desc.rect && !has_area(*desc.rect)) {
		egLOG_WARN("scene/camera", "'{}': the camera rect has no area or is not finite, it is dropped", name);
	} else {
		out.rect = desc.rect;
	}
	reg.emplace_or_replace<camera_pipeline>(e, std::move(out));
}
