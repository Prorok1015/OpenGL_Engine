#include <snk/scene/scn_model.h>
#include <entt/entt.hpp>

#include <algorithm>
#include <cstddef>

namespace
{
	// Deeper than this the walk steps without recursion, searching the parent's list at every step.
	constexpr int k_max_recursion = 256;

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

	struct node_search
	{
		const entt::registry& reg;
		std::string_view name;
		// No more nodes than there are entities: a children list that is no tree does not walk forever.
		std::size_t left;

		bool is_it(entt::entity node) const
		{
			const auto* named = reg.try_get<scn::name_component>(node);
			return named && named->name == name;
		}

		entt::entity below(entt::entity node, int depth)
		{
			const auto* kids = reg.try_get<scn::children_component>(node);
			if (!kids) return entt::null;
			for (const entt::entity child : kids->children) {
				if (!reg.valid(child)) continue;
				if (left == 0) break;
				--left;
				if (is_it(child)) return child;
				const entt::entity found = depth < k_max_recursion ? below(child, depth + 1) : below_stepping(child);
				if (found != entt::null) return found;
			}
			return entt::null;
		}

		entt::entity below_stepping(entt::entity top)
		{
			entt::entity at = first_valid(reg, top);
			while (at != entt::null && left > 0) {
				--left;
				if (is_it(at)) return at;
				const entt::entity child = first_valid(reg, at);
				at = child != entt::null ? child : next_beside(reg, at, top);
			}
			return entt::null;
		}
	};
}

entt::entity scn::find_node(const entt::registry& reg, entt::entity node, std::string_view name)
{
	if (!reg.valid(node)) return entt::null;
	node_search search{ reg, name, reg.storage<entt::entity>()->size() };
	return search.below(node, 0);
}
