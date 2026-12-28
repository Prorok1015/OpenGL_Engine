#pragma once
#include "edt_light_change.h"
#include "edt_node_patch.h"
#include <initializer_list>
#include <string_view>
#include "edt_scene_history.h"
#include "edt_ui_elements.h"
#include <snk/scene/level/scn_prefab_desc.h>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>
#include <functional>
#include <glm/vec3.hpp>
#include <entt/fwd.hpp>

namespace edt
{
	class scene_document;
	struct editor_services;

	class scene_editor
	{
	public:
		using prefab_node = scn::prefab_desc::prefab_node;

		// Where a node-id path (as in scn::node_id_component) leads in the edited desc. `owner` is the deepest node
		// of that desc on the path; `target` are the ids below it, inside the prefab it instantiates, so a
		// non-empty target means the node can only be changed through override records on `owner`.
		struct node_address {
			prefab_node* owner = nullptr;
			std::vector<uint64_t> target;
		};

		scene_editor(scene_document& state, editor_services& services);
		~scene_editor();
		scene_editor(const scene_editor&) = delete;
		scene_editor& operator=(const scene_editor&) = delete;

		void create_entity(const std::string& type_name);
		void create_entity_from_node(prefab_node node);
		// A node of the world's root, one step of undo.
		void move_node(uint64_t node_id, const glm::vec3& position);
		// Puts `node` at `position`. An instance keeps the turn and the size of the prefab's root, which its own transform replaces.
		static void place_node(prefab_node& node, const glm::vec3& position, const prefab_node* prefab_root);
		void delete_entity(uint64_t node_id);
		void delete_entities(const std::vector<uint64_t>& node_ids);
		void duplicate_entity(uint64_t node_id);
		void duplicate_entities(const std::vector<uint64_t>& node_ids);
		// new_parent_id 0 = the root. insert_index: -1 = as last child of the parent, 0 / 1 = before / after the node new_parent_id.
		void reparent_entity(uint64_t node_id, uint64_t new_parent_id, int insert_index);
		void on_transform_committed(std::span<const uint64_t> path, glm::vec3 pos, glm::vec3 rot, glm::vec3 scale);
		// Writes the ui_anchor offsets of the dragged elements, one undo step for all.
		bool on_ui_moved(std::span<const moved_element> moved);
		// A drag of a light's handle in the Scene view, one step of undo (#2043).
		bool on_light_changed(const light_change& change);

		// Reloads the active world from its desc. False when there is nothing to push to (no level, no such world).
		// Edits do not call this directly: scene_document::commit does.
		bool serialize_and_push();
		// Reloads world `index` from its desc, the editor camera kept when it is the active one.
		bool reload_world(std::size_t index);
		// Field edits of the active world applied to its live entities (#1190); false: nothing applied, rebuild instead.
		bool patch_nodes(std::span<const scene_node_edit> edits);
		bool preview_placement(const prefab_node& node);
		void sync_ecs_transforms_to_desc();
		// What sync_ecs_transforms_to_desc writes, written into `worlds` (a copy of the document's world descs, same order)
		// instead: the document is not touched (#1186). False when there is no live active world to read.
		bool write_live_transforms_into(std::vector<scn::world_desc>& worlds) const;

		// Copies a live transform into the node. A node that references a desc and has no transform of its own is
		// placed by the referenced prefab; that placement is not the user's, so it is left alone.
		static void write_live_transform(prefab_node& node, const glm::mat4& local);

		// Name for a new root node; only for display, nodes are identified by id.
		std::string make_unique_key(const std::string& base_name) const;

		static prefab_node* find_node_by_id(std::vector<prefab_node>& nodes, uint64_t node_id);
		static bool remove_node_by_id(std::vector<prefab_node>& nodes, uint64_t node_id);
		static std::vector<prefab_node>* find_parent_children(std::vector<prefab_node>& nodes, uint64_t node_id);
		static node_address resolve_node_path(std::vector<prefab_node>& nodes, std::span<const uint64_t> path);

		// Callbacks set by the coordinator
		std::function<void()> on_before_modify;
		// Where a new node goes in the active world (#2090); unset or nothing: the origin.
		std::function<std::optional<glm::vec3>()> placement;
		std::function<void(entt::registry&)> on_save_camera;
		std::function<void(entt::registry&)> on_inject_camera;

	private:
		// `set` gets the fields of the node's component of one of `types`: its own, or an instance's override records.
		bool write_component_fields(std::span<const std::uint64_t> path, std::initializer_list<std::string_view> types,
			const std::function<void(boost::json::object&)>& set);
		// Play runs: the edit is refused (logged) before it touches the desc.
		bool edits_locked() const;

		scene_document& m_state;
		editor_services& m_services;
		instance_placement_preview m_placement_preview;
	};
}
