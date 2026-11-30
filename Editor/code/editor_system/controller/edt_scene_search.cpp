#include "edt_scene_search.h"
#include "edt_scene_document.h"
#include <snk/scene/level/scn_world_desc.h>
#include <vector>

namespace {
	void walk(const std::vector<scn::prefab_desc::prefab_node>& nodes, std::vector<std::uint64_t>& path, const std::string& world,
		const std::function<void(const edt::scene_search_node&)>& visit)
	{
		for (const scn::prefab_desc::prefab_node& node : nodes) {
			if (node.node_id == 0) continue;
			path.push_back(node.node_id);
			visit({ path, node.name, world });
			walk(node.children, path, world, visit);
			path.pop_back();
		}
	}
}

void edt::visit_scene_nodes(const scene_document& state, const std::function<void(const scene_search_node&)>& visit)
{
	const scn::world_desc* desc = state.active_world_desc();
	const std::string* name = state.active_world_name();
	if (!desc) return;
	std::vector<std::uint64_t> path;
	walk(desc->get_root().children, path, name ? *name : std::string{}, visit);
}
