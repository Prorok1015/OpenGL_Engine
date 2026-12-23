#pragma once
#include <snk/scene/level/scn_prefab_desc.h>
#include <cstdint>
#include <span>
#include <string>

namespace desc { class desc_system; }

namespace edt
{
	// A node of the scene made into a prefab of its own (#1824), the part that needs no files and no editor. The node's content becomes
	// the root of the prefab and the node an instance of it. No id changes: the instance keeps the id of the node and the children keep
	// theirs in the file, so the path of every node below stays what it was (override records, timelines, the selection).
	namespace prefab_from_node
	{
		using prefab_node = scn::prefab_desc::prefab_node;

		// Why the node at `path` (ids from the root of its world) cannot become a prefab, empty when it can: it is an instance already, or a
		// component below it names a node outside it or a memory:// file, which a file of the project cannot keep.
		std::string refusal(const desc::desc_system& descs, const prefab_node& node, std::span<const std::uint64_t> path);

		// The content of the file: the root has no transform of its own, the instance keeps the place.
		scn::prefab_desc content_of(const prefab_node& node);

		// What stands in the scene instead of `node`: its name, id and place, and nothing but the reference to `prefab` under `key`.
		prefab_node instance_of(const prefab_node& node, res::res_handle<desc::desc_base> prefab, const std::string& key);
	}
}
