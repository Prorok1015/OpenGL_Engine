#pragma once
#include <snk/scene/level/scn_prefab_desc.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace scn { class ecs_assembler; }

namespace edt
{
	// A node of the scene made into a prefab of its own (#1824), the part that needs no files and no editor. The node's content
	// becomes the root of the prefab and the node an instance of it. No id changes: the instance keeps the id of the node and
	// the children keep theirs in the file, so the path of every node below stays what it was (override records, timelines, the
	// selection).
	namespace prefab_from_node
	{
		using prefab_node = scn::prefab_desc::prefab_node;

		// Why `node` cannot become a prefab, empty when it can. Judged with every prefab and record below it expanded, as a
		// spawn builds it. Refused: an instance; a component that names a node by its path from the root of a world (a second
		// instance would name the node of the first) or a node outside this one; a memory:// file; prefabs that would then be
		// nested deeper than `nesting_limit`.
		std::string refusal(const scn::ecs_assembler& assembler, const prefab_node& node,
			std::size_t nesting_limit = scn::spawn_limits{}.nesting_depth);

		// Why the records of the nodes above the one at `path` (ids from `world_root`) do not survive the change, empty when they
		// do: a record of a component of the node itself finds none on the instance.
		std::string outer_record_refusal(const prefab_node& world_root, std::span<const std::uint64_t> path);

		// The content of the file: the root has no transform of its own, the instance keeps the place.
		scn::prefab_desc content_of(const prefab_node& node);

		// What stands in the scene instead of `node`: its name, id and place, and nothing but the reference to `prefab`, under a
		// key made of `name` that no component of the node had.
		prefab_node instance_of(const prefab_node& node, res::res_handle<desc::desc_base> prefab, std::string_view name);
	}

	// The files of the prefabs the nodes below `root` instantiate, sorted, each once.
	std::vector<std::string> instantiated_prefabs(const scn::prefab_desc::prefab_node& root);
}
