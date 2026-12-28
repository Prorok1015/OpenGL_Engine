#pragma once
#include <snk/editor/edt_panel_base.h>
#include <snk/scene/level/scn_world_desc.h>
#include "edt_prefab_create_window.h"
#include "edt_shape_menu.h"
#include "edt_viewport_click.h"
#include <functional>
#include <memory>
#include <optional>
#include <vector>
#include <string>
#include <unordered_set>
#include <cstdint>

namespace edt::override_edit { class view_cache; }
namespace edt { class ui_probe; }

namespace edt
{
	class scene_hierarchy_panel : public panel_base
	{
	public:
		scene_hierarchy_panel();

		void set_world_desc(scn::world_desc* desc);
		// Composed expansions of instances (shared with the inspector); null lists no instantiated nodes.
		void set_view_cache(std::shared_ptr<override_edit::view_cache> cache);
		// Reports the rows, expand arrows and world tabs (headless smoke, editor/ui_probe); null: nothing.
		void set_ui_probe(std::shared_ptr<ui_probe> probe) { m_ui_probe = std::move(probe); }
		void set_on_node_selected(std::function<void(scn::prefab_desc::prefab_node*)> cb);
		void set_on_delete_node(std::function<void(uint64_t node_id)> cb);
		void set_on_delete_nodes(std::function<void(const std::vector<uint64_t>&)> cb);
		void set_on_create_node(std::function<void(const std::string& type_name)> cb);
		// A shape picked in "Add shape" (the request names the parent); called after the frame's tree is drawn, so the edit may rebuild the world.
		void set_on_add_shape(std::function<void(const shape_request&)> cb) { m_on_add_shape = std::move(cb); }
		// A prefab of the engine picked in "Effects": added to the scene.
		void set_on_add_effect(std::function<void(const res::tag&, const std::string& name)> cb) { m_on_add_effect = std::move(cb); }
		// "Create Prefab from Node..." on a node of the world (#1824): `check` says why a name cannot be taken, `create` gets the path of the
		// node from the world root and returns why it was not made. Called after the frame's tree is drawn. Null: no item.
		using create_prefab_fn = std::function<std::string(const std::vector<uint64_t>& path, const std::string& folder, const std::string& name)>;
		void set_prefab_creator(prefab_create_form::check_fn check, create_prefab_fn create)
		{
			m_check_prefab = std::move(check);
			m_create_prefab = std::move(create);
		}
		void set_on_rename_node(std::function<void(const std::string& old_name, const std::string& new_name)> cb);
		void set_on_duplicate_node(std::function<void(uint64_t node_id)> cb);
		void set_on_duplicate_nodes(std::function<void(const std::vector<uint64_t>&)> cb);
		void set_on_reparent_node(std::function<void(uint64_t node_id, uint64_t new_parent_id, int insert_index)> cb);

		scn::prefab_desc::prefab_node* get_selected_node() const { return m_selected_node; }
		bool is_selected_readonly() const { return m_selected_readonly; }
		// Node-id path of the selection from the world root (a node inside an instance: the instance's path, then its ids).
		const std::vector<uint64_t>& get_selected_path() const { return m_selected_path; }
		// For a node of an instantiated prefab: the instance node that holds its override records, and the ids below it.
		scn::prefab_desc::prefab_node* get_selected_owner() const { return m_selected_owner; }
		const std::vector<uint64_t>& get_selected_target() const { return m_selected_target; }
		void set_selected_node(scn::prefab_desc::prefab_node* node);
		// Opens the inline rename of `node`. It follows the node by id: an edit that moves the node keeps it, one that
		// removes the node cancels it at the next frame.
		void begin_rename(const scn::prefab_desc::prefab_node& node);
		// The id of the node being renamed, 0 when none.
		uint64_t renaming() const { return m_rename_id; }
		// Nodes (by id, in the shown world) an agent changed since the last save or accept: shown "(agent)".
		void set_agent_marks(std::function<bool(uint64_t node_id)> marked) { m_agent_marked = std::move(marked); }

		// Multi-world support
		void set_world_names(std::vector<std::string> names, int active_idx = 0);
		void set_on_world_changed(std::function<void(int)> cb) { m_on_world_changed = std::move(cb); }
		// True while the document must not change (Play): nodes and worlds can be selected, not created, renamed,
		// duplicated, deleted or moved; a hint says why.
		void set_edits_locked(std::function<bool()> locked) { m_edits_locked = std::move(locked); }
		// Selects the node at `path` (node ids from the world root; for a node inside an instance the instance's path,
		// then `target`, its ids below the instance) as a click would, the node-selected callback included. False when
		// the shown world has no such node.
		bool select_path(const std::vector<uint64_t>& path, const std::vector<uint64_t>& target);
		// The nodes of the shown world at `paths` (a box in the viewport, #1327), changed in the selection as `op` says: replace makes them
		// the selection (none: clears it), add joins them to it, remove takes them out of it. A path that reaches into a prefab instance
		// stands for the instance node it passes through (its own ids first, the rest is the instance's inside); a path that names no node
		// of the world is skipped. The last node added is the primary one (the Inspector's); the node-selected callback runs once, when
		// something changed.
		void select_paths(const std::vector<std::vector<uint64_t>>& paths, pick_op op);
		// The ids of the selected nodes of the shown world, ascending: the several of a multi-selection, else the one node (none for a
		// node inside an instance, which is not a node of the desc).
		std::vector<uint64_t> selected_node_ids() const;
		// The selection by ids, for an edit that makes the node pointers stale.
		struct kept_selection
		{
			// The primary node (the Inspector's) from the world root; its first `own` ids are nodes of the desc, the rest lie inside an instance.
			std::vector<uint64_t> primary;
			std::size_t own = 0;
			// The several nodes of a multi-selection in the order of the tree, empty for one node.
			std::vector<std::vector<uint64_t>> several;
		};
		kept_selection keep_selection() const;
		// Selects what is still there of `kept` as a click would; a node that moved to another parent is found by its id. Nothing is
		// selected in place of a node that is gone (its parent, say): Delete and the gizmo act on the selection. False when none is left.
		bool restore_selection(const kept_selection& kept);
		void set_on_create_world(std::function<void(const std::string&)> cb) { m_on_create_world = std::move(cb); }

	protected:
		void on_render() override;
		void on_hidden() override;

	private:
		const char* get_type_prefix(const scn::prefab_desc::prefab_node& node) const;
		bool node_matches_filter(const scn::prefab_desc::prefab_node& node, const std::string& lower_filter) const;
		void draw_node(scn::prefab_desc::prefab_node& node, const std::string& lower_filter, int& flat_index);
		void draw_instance_children(scn::prefab_desc::prefab_node& owner, std::vector<uint64_t>& target);
		bool find_path(const std::vector<scn::prefab_desc::prefab_node>& nodes, const scn::prefab_desc::prefab_node* wanted, std::vector<uint64_t>& path) const;
		std::vector<uint64_t> path_now(const std::vector<uint64_t>& path, std::size_t own) const;
		void notify_selected();
		const scn::prefab_desc* get_referenced_prefab(const scn::prefab_desc::prefab_node& node) const;
		bool may_hold_instance(const scn::prefab_desc::prefab_node& node) const;
		void draw_world_tabs();
		void draw_new_world_popup();
		bool locked() const { return m_edits_locked && m_edits_locked(); }
		void collect_flat_order(const std::vector<scn::prefab_desc::prefab_node>& nodes, const std::string& lower_filter);
		void delete_selected();
		void duplicate_selected();

		scn::world_desc* m_world_desc = nullptr;
		std::shared_ptr<ui_probe> m_ui_probe;
		scn::prefab_desc::prefab_node* m_selected_node = nullptr;
		scn::prefab_desc::prefab_node  m_instance_selection; // m_selected_node points here for a node inside an instance
		std::shared_ptr<override_edit::view_cache> m_view_cache;
		bool m_selected_readonly = false;
		std::vector<uint64_t> m_selected_path;
		scn::prefab_desc::prefab_node* m_selected_owner = nullptr;
		std::vector<uint64_t> m_selected_target;

		// Multi-selection
		std::unordered_set<scn::prefab_desc::prefab_node*> m_multi_selected;
		std::vector<scn::prefab_desc::prefab_node*>        m_flat_visible_nodes;
		int                                                 m_last_clicked_flat_idx = -1;

		std::function<void(scn::prefab_desc::prefab_node*)>          m_on_node_selected;
		std::function<void(uint64_t)>                                m_on_delete_node;
		std::function<void(const std::vector<uint64_t>&)>            m_on_delete_nodes;
		std::function<void(const std::string&)>                      m_on_create_node;
		std::function<void(const res::tag&, const std::string&)> m_on_add_effect;
		std::function<void(const std::string&, const std::string&)>  m_on_rename_node;
		std::function<void(uint64_t)>                                m_on_duplicate_node;
		std::function<void(const std::vector<uint64_t>&)>            m_on_duplicate_nodes;
		std::function<bool()>                                        m_edits_locked;
		std::function<void(uint64_t, uint64_t, int)>                 m_on_reparent_node;
		std::function<void(int)>                                      m_on_world_changed;
		std::function<void(const std::string&)>                      m_on_create_world;

		char m_filter[128]           = {};
		char m_rename_buf[256]       = {};
		uint64_t m_rename_id = 0;
		std::function<bool(uint64_t)> m_agent_marked;
		bool m_rename_seen = false; // drawn this frame
		bool m_rename_takes_focus = false;

		// World tabs
		shape_menu m_shape_menu;
		std::function<void(const shape_request&)> m_on_add_shape;
		std::optional<shape_request> m_pending_shape;
		// A delete, a duplicate or a move chosen while the tree is drawn: it changes the vectors the drawing walks through.
		std::function<void()> m_pending_edit;
		prefab_create_form::check_fn m_check_prefab;
		create_prefab_fn m_create_prefab;
		prefab_create_window m_prefab_window{ "Create Prefab from Node", "An undo brings the node back; the file stays in the project." };

		std::vector<std::string> m_world_names;
		int                      m_world_idx        = 0;
		bool                     m_force_tab_switch = false;
		char                     m_new_world_buf[128] = {};
	};
}
