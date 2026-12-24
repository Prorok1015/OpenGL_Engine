#include <snk/scene/scn_model.h>
#include <entt/entt.hpp>

#include <algorithm>
#include <cstddef>

namespace
{
	entt::entity first_valid(const entt::registry& reg, entt::entity node)
	{
		const auto* kids = reg.try_get<scn::children_component>(node);
		if (!kids) return entt::null;
		const auto found = std::ranges::find_if(kids->children, [&](entt::entity child) { return reg.valid(child); });
		return found == kids->children.end() ? entt::entity{ entt::null } : *found;
	}

	// The node after `node` in a depth first walk of what is under `top`, without its own children; entt::null after the last.
	entt::entity next_beside(const entt::registry& reg, entt::entity node, entt::entity top)
	{
		while (node != top) {
			const auto* parent = reg.try_get<scn::parent_component>(node);
			const auto* kids = parent && reg.valid(parent->parent) ? reg.try_get<scn::children_component>(parent->parent) : nullptr;
			if (!kids) return entt::null;
			auto at = std::ranges::find(kids->children, node);
			if (at == kids->children.end()) return entt::null;
			at = std::find_if(at + 1, kids->children.end(), [&](entt::entity child) { return reg.valid(child); });
			if (at != kids->children.end()) return *at;
			node = parent->parent;
		}
		return entt::null;
	}
}

entt::entity scn::find_node(const entt::registry& reg, entt::entity node, std::string_view name)
{
	if (!reg.valid(node)) return entt::null;
	// No more steps than there are entities: a children list that is no tree does not walk forever.
	std::size_t left = reg.storage<entt::entity>()->size();
	entt::entity at = first_valid(reg, node);
	while (at != entt::null && left-- > 0) {
		if (const auto* named = reg.try_get<name_component>(at); named && named->name == name) return at;
		const entt::entity below = first_valid(reg, at);
		at = below != entt::null ? below : next_beside(reg, at, node);
	}
	return entt::null;
}
