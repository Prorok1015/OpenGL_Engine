#pragma once
#include "edt_document_history.h"
#include <snk/scene/level/scn_world_desc.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <unordered_map>
#include <vector>

// The scene's side of the undo history (#141-#144): the committed state of every world by node id, and the change one
// commit made, found by comparing the worlds with it.
namespace edt
{
	// A node as the history keeps it: its own fields without its children, and where it sits.
	struct scene_node_state
	{
		std::uint64_t parent = 0;   // the id of its parent; nothing for the root
		std::uint64_t previous = 0; // the sibling just before it; 0: the first child
		int depth = 0;              // 0: the world's root, found by its place (a default root has no id)
		scn::prefab_desc::prefab_node node; // children left out
	};

	// What the last commit cost: every node is compared, only the changed ones are copied.
	struct scene_commit_stats
	{
		std::size_t nodes_compared = 0;
		std::size_t snapshots_copied = 0;
		std::size_t changes = 0;
	};

	// One node of one world before and after a commit; no `before`: it was created, no `after`: it was removed.
	struct scene_node_change
	{
		std::size_t world = 0;
		std::uint64_t id = 0;
		std::optional<scene_node_state> before;
		std::optional<scene_node_state> after;
		// Only where it sits changed, not what is in it: before and after hold no copy of the node (placement_of).
		bool positional = false;
		// Positional under the same parent, and it is the node that was moved there, not one a sibling shifted.
		bool moved_among_siblings = false;
	};

	// What one commit changed in a world besides its nodes: the list of its systems (world_desc::get_systems).
	struct scene_world_change
	{
		std::size_t world = 0;
		std::vector<std::string> before;
		std::vector<std::string> after;
	};

	// A change of the node's own fields that can be applied to its live entity without rebuilding the world: the same
	// node in the same place with the same set of components (none of them a prefab reference, none with edit records),
	// no override records of the node. Anything else is structural (#1190).
	struct material_target
	{
		std::vector<std::uint64_t> target; // the node inside the instance, as in override_record::target
		std::string component;             // the key of its mesh_node_desc component
	};

	// `material_targets` (#1403): the only records of the node that changed are `set` records of `/material`; then nothing
	// else of the node changed (transform, name, components stay false/empty), since the node is an instance and its
	// entity is not touched, only the material of each target below it.
	struct scene_node_edit
	{
		std::size_t world = 0;
		std::uint64_t id = 0;
		bool transform = false;
		bool name = false;
		std::vector<std::string> components; // the components whose data changed
		std::vector<material_target> material_targets{};
	};

	class scene_history_index
	{
	public:
		enum class diff_result
		{
			changed,
			unchanged,
			// A node without an id, an id twice in one world, or another number of worlds: nothing can be compared.
			unavailable,
		};

		// From the worlds as they are now; false (and not valid) when a world has a node without an id or an id twice.
		bool rebuild(const std::vector<scn::world_desc>& worlds);
		bool valid() const { return m_valid; }

		// What changed since the index was taken, as one history change applying to `worlds`; the index moves on to now.
		diff_result diff(std::vector<scn::world_desc>& worlds, std::unique_ptr<history_change>& change, scene_commit_stats& stats);

		// The last diff() as field edits only: true with the edits, or false when it had a structural change, a change of
		// a world's systems, a removed or created node, a move or nothing at all. Cleared by every diff().
		bool last_diff_is_field_edits() const { return m_last_field_edits_only; }
		const std::vector<scene_node_edit>& last_field_edits() const { return m_last_edits; }
		// What undoing or redoing `changes` leaves to patch: only edits of materials of instances (#1403), else it is a
		// rebuild as before; replaces last_field_edits().
		// One history record can hold several changes (an agent's group): the patch is for the record only when ALL of them are
		// material edits. begin_applied() before the record's changes are applied, note_applied() for each, end_applied() after.
		void begin_applied();
		void note_applied(const std::vector<scene_node_change>& changes, bool has_world_changes, bool undo);
		void end_applied();

		// Brings the node `id` of `world` to `state` in the index (nullopt: removes it); used when a change is applied.
		void set(std::size_t world, std::uint64_t id, const std::optional<scene_node_state>& state);
		// Moves the node in the index, keeping what the index has in it.
		void set_place(std::size_t world, std::uint64_t id, const scene_node_state& place);
		// Takes the depth of every node of `world` from `desc`, whose structure the index already holds.
		void refresh_depths(std::size_t world, const scn::world_desc& desc);

		// Brings the systems of `world` to `names` in the index; used when a change is applied.
		void set_systems(std::size_t world, std::vector<std::string> names);

		// The worlds changes were applied to since the last call: their contexts have to be rebuilt.
		std::vector<std::size_t> take_touched();
		const std::vector<std::size_t>& touched() const { return m_touched; }
		void touch(std::size_t world);

	private:
		std::vector<std::unordered_map<std::uint64_t, scene_node_state>> m_worlds;
		std::vector<std::vector<std::string>> m_systems; // parallel to m_worlds
		std::vector<std::size_t> m_touched;
		std::vector<scene_node_edit> m_last_edits;
		bool m_last_field_edits_only = false;
		bool m_applying = false;
		bool m_applied_material_only = false;
		bool m_valid = false;
	};

	// Where `state` puts its node, without what is in it; `id` names the node when `state` has none.
	scene_node_state placement_of(const scene_node_state& state, std::uint64_t id = 0);
	// The world and node id of a key "node:<world>:<id hex>" of a scene change.
	std::optional<std::pair<std::size_t, std::uint64_t>> parse_node_key(std::string_view key);
	// Copies a node's own fields, not its children.
	scn::prefab_desc::prefab_node shallow_copy(const scn::prefab_desc::prefab_node& node);
	// Whether two nodes are equal in their own fields (components by type, parent reference and overrides).
	bool same_shallow(const scn::prefab_desc::prefab_node& a, const scn::prefab_desc::prefab_node& b);

	// Brings the nodes of `changes` in `worlds` to their state before (`undo`) or after the commit, and the index with
	// them: nodes placed parents first, removed ones last.
	void apply_scene_changes(std::vector<scn::world_desc>& worlds, scene_history_index& index,
		const std::vector<scene_node_change>& changes, bool undo);
}
