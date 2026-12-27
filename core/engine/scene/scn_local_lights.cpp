#include <snk/scene/scn_local_lights.h>
#include <entt/entity/registry.hpp>

void scn::assemble_point_light(entt::registry& reg, entt::entity e, const point_light_desc& desc, std::string_view)
{
	reg.emplace_or_replace<scn::point_light>(e, scn::point_light{ .color = desc.color, .intensity = desc.intensity, .range = desc.range });
}

void scn::assemble_spot_light(entt::registry& reg, entt::entity e, const spot_light_desc& desc, std::string_view)
{
	reg.emplace_or_replace<scn::spot_light>(e, scn::spot_light{ .color = desc.color, .intensity = desc.intensity, .range = desc.range,
		.inner_angle = desc.inner_angle, .outer_angle = desc.outer_angle });
}
