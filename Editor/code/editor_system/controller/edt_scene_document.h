#pragma once
#include "../autosave/edt_autosave_source.h"
#include "edt_document_parts.h"
#include "edt_editor_camera.h"
#include "edt_scene_history.h"
#include <snk/command/cmd_types.h>
#include <snk/editor/edt_document.h>
#include "edt_document_history.h"
#include <snk/model_codec/res_tag.h>
#include <snk/scene/level/scn_world_desc.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace edt
{
	class editor_events;

	// What a commit does besides marking the document changed.
	enum class commit_mode
	{
		push,       // the edit changed a desc: reload the active world from it
		state_only, // the level was changed in place (a world was added, a level was created): nothing to reload, no document_changed
	};

	// The level being edited: its identity, its world descs, the dirty flag and the single entry point for edits
	// (commit). The level's context set belongs to the context_manager (editor_services::level_set()).
	class scene_document final : public document, public autosave_source
	{
	public:
		// Level identity
		res::tag editor_tag;
		res::tag level_tag;
		std::string level_name;
		// The root __guid the level file in level_tag has, written back by a save; empty when it has none. Not the level's
		// ID (its .resource, asset_index::id_of): a project's migration takes it out and nothing makes one up (#772).
		std::string level_guid;
		// __parent of the level file read; a save writes it and only what differs from it (#812). Invalid: none.
		res::tag level_parent;
		// The root __version of the level file as it was loaded (0: none, a new level): a save over an older one says that
		// older editors will not open it any more (#761, R26).
		int level_file_version = 0;

		// Multi-world state
		std::vector<scn::world_desc> world_descs;
		std::vector<std::string> world_names;
		std::vector<std::vector<std::string>> worlds_systems_list;
		// The file each world was loaded from: world_descs holds copies, and a copy of a desc has no tag (#993).
		// Empty for a world without one; may be shorter than world_descs, so read it through world_tag().
		std::vector<res::tag> world_tags;
		// -1 (or any index outside world_descs) = the level has no worlds; use the accessors below, never index directly.
		int active_world_idx = 0;
		// Bumped on every change of the edited descs (and of which one is edited); caches of derived views key on it.
		// Never 0: an expected_generation of 0 means "not given", so a document at 0 could not be guarded.
		uint64_t desc_generation = 1;
		void touch_descs() { ++desc_generation; }

		// Survives the reload of the editor world, which recreates the camera entity.
		editor_camera_state camera;

		bool has_active_world() const { return active_world_idx >= 0 && active_world_idx < static_cast<int>(world_descs.size()); }
		scn::world_desc* active_world_desc() { return has_active_world() ? &world_descs[active_world_idx] : nullptr; }
		const scn::world_desc* active_world_desc() const { return has_active_world() ? &world_descs[active_world_idx] : nullptr; }
		res::tag world_tag(std::size_t world) const { return world < world_tags.size() ? world_tags[world] : res::tag{}; }
		res::tag active_world_tag() const { return has_active_world() ? world_tag(static_cast<std::size_t>(active_world_idx)) : res::tag{}; }
		// Name of the active world as the level knows it, null when there is none.
		const std::string* active_world_name() const
		{
			return has_active_world() && active_world_idx < static_cast<int>(world_names.size()) ? &world_names[active_world_idx] : nullptr;
		}

		// Every edit of the level ends here: bumps the generation, records what the edit changed in the history (the
		// worlds are compared with the last commit by node id, #141), pushes the descs of the worlds it changed to the
		// level (commit_mode::push: the active one through the pusher, the others through the world reloader; an edit
		// that changed no desc still rebuilds the active world) and tells document_changed. The generation grows by exactly one per commit (the pusher must not bump it again).
		// `label` names the edit in the log and the Edit menu. A push that finds nothing to push to (no level loaded) does
		// not announce; commit_mode::state_only never does, and is a boundary of the history (the world list changed).
		// While edits are locked (Play, edits_locked()) a commit is refused: logged, nothing changes.
		void commit(std::string_view label, commit_mode mode = commit_mode::push);
		// Set by play_session for the time Play runs. Every edit path (panels, gizmo, scene_editor, world_controller,
		// scene.* and agent.session.* commands, Edit > Undo/Redo) checks edits_locked() before it touches the descs.
		void set_edits_locked(bool locked) { m_edits_locked = locked; }
		bool edits_locked() const override { return m_edits_locked; }
		// Announces document_changed for the current generation; commit does it after the push.
		void notify_changed();
		// The document is as saved: undo or redo back to here makes it clean again (#144).
		void mark_clean();

		// The undo history (#141): commits record into it, undo/redo/rollback below apply it and push like a commit.
		document_history& history() { return m_history; }
		const document_history& history() const { return m_history; }
		// False while edits are locked.
		bool undo() override;
		bool redo() override;
		std::optional<history_entry> next_undo_entry() const override;
		std::optional<history_entry> next_redo_entry() const override;

		// The nodes {world index, node id} the applied edits of an agent changed since the last save or accept: what the
		// panels mark "changed by agent". Undoing such an edit unmarks its nodes, redoing it marks them again.
		const std::set<std::pair<std::size_t, std::uint64_t>>& agent_changes() const;
		bool has_agent_changes() const override { return !agent_changes().empty(); }
		// A person took the agent's edits as they are: they are no longer marked (saving does the same).
		void accept_agent_changes() override;
		// The before-apply hook runs only when the rollback undoes something.
		rollback_result rollback_group(std::uint64_t group);
		// Forgets the history and takes the worlds as they are now as its start: after a load, a level reload, the game
		// layer letting go of the level. Dirty stays as it was.
		void reset_history();
		// Takes the worlds as they are now without recording a change (the live transforms written back before a save).
		void rebase_history();
		// Whether a file of the project is there. With it an undo, a redo or a rollback that brings instances of a prefab back
		// warns when the prefab's file has gone meanwhile (#1824).
		void set_file_exists(std::function<bool(const res::tag&)> exists) { m_file_exists = std::move(exists); }
		// The prefab files the last undo, redo or rollback found missing.
		const std::vector<std::string>& missing_prefabs() const { return m_missing_prefabs; }
		// Runs before undo, redo, a rollback or an edit that calls about_to_change() changes the worlds: pointers into them (the
		// selection) go stale.
		void set_before_worlds_change(std::function<void()> fn) { m_before_change = std::move(fn); }
		// Runs when a commit, an undo, a redo or a rollback is over: the worlds are rebuilt and document_changed was announced.
		void set_after_worlds_change(std::function<void()> fn) { m_after_change = std::move(fn); }
		// For an edit that adds, removes or moves nodes: called right before it touches the descs, commit() follows.
		void about_to_change() { if (m_before_change) m_before_change(); }
		// Who makes the edits committed now; edits of an agent are recorded as its (AI_INTEGRATION.md §3.4).
		const cmd::origin& edit_origin() const { return m_origin; }
		cmd::origin exchange_edit_origin(cmd::origin origin) { return std::exchange(m_origin, std::move(origin)); }
		// Draws the fields of a node of the active world while a person still drags them (#2200): nothing is committed. False
		// for a node that is not one of the active world, or one that only a rebuild of the world can show.
		bool preview(const scn::prefab_desc::prefab_node& node, bool transform, std::vector<std::string> components);
		// What the last commit compared and copied.
		const scene_commit_stats& last_commit_stats() const { return m_last_stats; }

		// Set by scene_editor, which knows how to reload a world from its desc. Returns false when it did nothing.
		void set_pusher(std::function<bool()> pusher) { m_pusher = std::move(pusher); }
		// Applies the field edits of the last commit (edit of a node's transform, name or component data) to the live entities of
		// the active world instead of rebuilding it; false: nothing was changed, the world is rebuilt as before. All or nothing.
		// Shows where a node the patcher refuses stands, while it is dragged.
		void set_placement_previewer(std::function<bool(const scn::prefab_desc::prefab_node&)> previewer) { m_placement_previewer = std::move(previewer); }
		void set_node_patcher(std::function<bool(std::span<const scene_node_edit>)> patcher) { m_node_patcher = std::move(patcher); }
		// Reloads world `index` (not the active one) from its desc after undo/redo changed it; set by scene_editor.
		void set_world_reloader(std::function<bool(std::size_t index)> reloader) { m_world_reloader = std::move(reloader); }
		// Where document_changed goes; set by document_manager.
		void bind_events(editor_events* events) override { m_events = events; }
		// How the level reaches the disk; set by the editor, which owns the level controller.
		void set_save_handlers(std::function<bool()> save, std::function<bool(const res::tag&)> save_as)
		{
			m_save = std::move(save);
			m_save_as = std::move(save_as);
		}

		std::string_view kind() const override { return "scene"; }
		const std::string& title() const override { return level_name; }
		const res::tag& source() const override { return level_tag; }
		bool is_dirty() const override { return m_unrecorded || !m_history.is_at_save_point(); }
		std::uint64_t generation() const override { return desc_generation; }
		bool can_save() const override { return editor_tag.is_valid() && m_save != nullptr; }
		save_result save() override;
		save_result save_as(const res::tag& target) override;
		// The level file was changed by someone else while the level had unsaved edits or Play ran (#1188): the level
		// controller set it, Save asks (a person) or refuses (an agent) until a Reload or an Overwrite clears it.
		bool changed_on_disk() const { return m_disk.changed(); }
		// Grows with each outside version of the file flagged: a banner the person put off comes back for the next one.
		std::uint64_t disk_change_serial() const { return m_disk.serial(); }
		void flag_changed_on_disk() { m_disk.flag(); }
		void clear_changed_on_disk() { m_disk.set_changed(false); }

		// What the level controller would write for the level as it is (#1186); empty with an error until the editor sets it.
		void set_autosave_capture(std::function<autosave_snapshot()> capture) { m_autosave_capture = std::move(capture); }
		autosave_snapshot autosave_capture() const override;

	private:
		void commit_worlds(std::string_view label, commit_mode mode);
		scene_history_index::diff_result record_edit(std::string_view label);
		// Runs `apply` (an undo, a redo, a rollback) between the before-apply hook and the reload of the worlds it changed.
		// False when one of them threw: the history was cleared (recover_from_apply).
		bool apply_history(std::string_view what, const std::function<void()>& apply);
		void recover_from_apply(std::string_view what, std::string_view error);
		std::vector<std::string> prefabs_in_use() const;
		// `before`: prefabs_in_use() of the worlds as they were.
		void look_for_returned_prefabs(std::string_view what, const std::vector<std::string>& before);
		void finish_apply();
		// Rebuilds the contexts of the worlds changed since the last call; document_changed if any was rebuilt.
		void reload_touched();
		// The active world's field edits applied in place; false: nothing was applied, the caller rebuilds.
		bool patch_touched();
		// worlds_systems_list follows the systems of the world descs, which an edit or an undo changes.
		void refresh_systems_cache();

		// Changed in a way the history does not hold (a new level, a world added, an edit it could not compare).
		bool m_unrecorded = false;
		bool m_edits_locked = false;
		disk_state m_disk{ disk_serial::every_flag };
		document_history m_history;
		scene_history_index m_index;
		scene_commit_stats m_last_stats;
		cmd::origin m_origin = cmd::origin::ui();
		std::function<void()> m_before_change;
		std::function<void()> m_after_change;
		std::function<bool(const res::tag&)> m_file_exists;
		std::vector<std::string> m_missing_prefabs;
		editor_events* m_events = nullptr;
		std::function<bool()> m_pusher;
		std::function<bool(std::span<const scene_node_edit>)> m_node_patcher;
		std::function<bool(const scn::prefab_desc::prefab_node&)> m_placement_previewer;
		std::function<bool(std::size_t)> m_world_reloader;
		std::function<autosave_snapshot()> m_autosave_capture;

		// Where the agent's edits a person has not looked at begin: the serial of the newest applied edit at the last save
		// or accept. An edit folded into an older record after it (undo, then the session edits again) is still newer.
		void move_agent_marks_to_now();
		std::uint64_t m_agent_from = 0;
		struct agent_changes_cache
		{
			bool valid = false;
			std::uint64_t generation = 0;
			std::uint64_t from = 0;
			std::set<std::pair<std::size_t, std::uint64_t>> nodes;
		};
		mutable agent_changes_cache m_agent_changes;
		std::function<bool()> m_save;
		std::function<bool(const res::tag&)> m_save_as;
	};

	// Edits committed while it lives are made by `origin` (an agent's session).
	class edit_origin_scope
	{
	public:
		edit_origin_scope(scene_document& document, cmd::origin origin)
			: m_document(document), m_previous(document.exchange_edit_origin(std::move(origin))) {}
		~edit_origin_scope() { m_document.exchange_edit_origin(std::move(m_previous)); }
		edit_origin_scope(const edit_origin_scope&) = delete;
		edit_origin_scope& operator=(const edit_origin_scope&) = delete;

	private:
		scene_document& m_document;
		cmd::origin m_previous;
	};
}
