#include <snk/scene/scn_text_effects.h>

#include <entt/entt.hpp>

void scn::assemble_text_effects(entt::registry& reg, entt::entity e, const text_effects_desc& desc, std::string_view)
{
	text_effects effects;
	effects.outline_width = desc.outline_width;
	effects.outline_color = desc.outline_color;
	effects.glow_radius = desc.glow_radius;
	effects.glow_color = desc.glow_color;
	effects.shadow_offset = desc.shadow_offset;
	effects.shadow_softness = desc.shadow_softness;
	effects.shadow_color = desc.shadow_color;
	reg.emplace_or_replace<text_effects>(e, effects);
}
