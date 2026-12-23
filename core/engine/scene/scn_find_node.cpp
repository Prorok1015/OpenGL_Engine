#include <snk/scene/scn_model.h>
#include "scn_ui_rects.h"
#include <entt/entt.hpp>

namespace
{
	entt::entity find_under(const entt::registry& reg, entt::entity node, std::string_view name, std::size_t depth)
	{
		const auto* kids = depth < scn::detail::max_ui_depth ? reg.try_get<scn::children_component>(node) : nullptr;
		if (!kids) return entt::null;
		for (const entt::entity child : kids->children) {
			if (!reg.valid(child)) continue;
			if (const auto* named = reg.try_get<scn::name_component>(child); named && named->name == name) return child;
			if (const entt::entity found = find_under(reg, child, name, depth + 1); found != entt::null) return found;
		}
		return entt::null;
	}
}

entt::entity scn::find_node(const entt::registry& reg, entt::entity node, std::string_view name)
{
	return reg.valid(node) ? find_under(reg, node, name, 0) : entt::entity{ entt::null };
}
