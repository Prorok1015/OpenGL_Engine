#include <snk/scene/ui/scn_ui_line.h>
#include <entt/entt.hpp>

void scn::assemble_ui_line(entt::registry& reg, entt::entity e, const ui_line_desc& desc, std::string_view)
{
	reg.emplace_or_replace<scn::ui_line>(e, scn::ui_line{ desc.points, desc.width, desc.color });
}
