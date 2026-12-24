#include <snk/scene/level/scn_display_fit_desc.h>
#include <entt/entt.hpp>

void scn::assemble_display_fit(entt::registry& reg, entt::entity e, const display_fit_desc& desc, std::string_view)
{
	reg.emplace_or_replace<display_fit>(e, display_fit{ desc.mode, desc.reference_height, desc.player_scale, desc.system_scale });
}
