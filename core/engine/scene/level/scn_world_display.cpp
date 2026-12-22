#include <snk/scene/level/scn_world_display_desc.h>
#include <snk/common/logger/engine_log.h>
#include <entt/entt.hpp>
#include <cmath>
#include <utility>

namespace
{
	bool is_finite(const glm::vec2& value)
	{
		return std::isfinite(value.x) && std::isfinite(value.y);
	}

	bool is_finite(const scn::display_anchors& anchors)
	{
		return is_finite(anchors.min) && is_finite(anchors.max) && is_finite(anchors.offset_min) && is_finite(anchors.offset_max);
	}

	// A negative scale mirrors the picture.
	bool shows_something(const glm::vec4& uv_rect)
	{
		return is_finite(glm::vec2{ uv_rect.x, uv_rect.y }) && is_finite(glm::vec2{ uv_rect.z, uv_rect.w }) && uv_rect.z != 0.f && uv_rect.w != 0.f;
	}
}

void scn::assemble_world_display(entt::registry& reg, entt::entity e, const world_display_desc& desc, std::string_view name)
{
	world_display out;
	out.world = desc.world;
	out.camera = desc.camera;
	out.output = desc.output;
	out.z = desc.z;
	if (desc.anchors && !is_finite(*desc.anchors)) {
		egLOG_WARN("scene/display", "'{}': the anchors of the display are not finite, they are dropped", name);
	} else {
		out.anchors = desc.anchors;
	}
	if (desc.uv_rect && !shows_something(*desc.uv_rect)) {
		egLOG_WARN("scene/display", "'{}': the uv_rect of the display is not finite or has no size, it is dropped", name);
	} else {
		out.uv_rect = desc.uv_rect;
	}
	reg.emplace_or_replace<world_display>(e, std::move(out));
}
