#include <snk/scene/scn_camera_pipeline_desc.h>
#include <snk/common/logger/engine_log.h>
#include <entt/entt.hpp>

void scn::assemble_camera_pipeline(entt::registry& reg, entt::entity e, const camera_pipeline_desc& desc, const std::string_view name)
{
	camera_pipeline out;
	if (!desc.pipeline.empty()) {
		if (desc.pipeline.starts_with("res://")) {
			out.pipeline = res::tag{ desc.pipeline };
		} else {
			egLOG_WARN("scene/camera", "'{}': the camera pipeline '{}' is not a res:// tag, the project's default draws", name, desc.pipeline);
		}
	}
	out.cull_mask = spatial_mask::from_raw(desc.cull_mask);
	out.refresh = desc.refresh;
	out.rect = desc.rect;
	reg.emplace_or_replace<camera_pipeline>(e, std::move(out));
}
