#include <snk/scene/level/scn_display_input_desc.h>
#include <entt/entt.hpp>

void scn::assemble_display_input(entt::registry& reg, entt::entity e, const display_input_desc& desc, std::string_view)
{
	reg.emplace_or_replace<display_input>(e, display_input{ desc.mode, desc.modal_to_world });
}
