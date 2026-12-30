#pragma once
#include "../autosave/edt_autosave_source.h"
#include "edt_desc_file_commands.h"
#include "edt_document_parts.h"
#include "edt_editor_camera.h"
#include "edt_prefab_history.h"
#include <snk/editor/edt_document.h>
#include <snk/model_codec/res_tag.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <functional>
#include <entt/entt.hpp>

namespace res
{
	class resource_system;
}

namespace scn
{
	class prefab_desc;
}

namespace edt
{
	struct editor_services;
	class editor_events;

	// Marker component — distinguishes prefab preview camera from editor camera
	struct prefab_camera_tag {};

	// A prefab opened in the Prefab Editor: the owner of the set "preview:<tag>" while it is open, with a working copy
	// (a prefab_desc of its own, never the cache's) that edit() changes, apply (save()) writes and revert() takes from the
	// file again (#147, EPIC-25 US-25-2). The state is the editor's: no field was added to an engine type.
	class prefab_document final : public previewable_document, public autosave_source
	{
	public:
		explicit prefab_document(editor_services& services);
		~prefab_document() override;

		void open(const res::tag& prefab_tag) override;
		// Why `loaded` cannot be edited here (empty: it can). A world is a prefab_desc by type, but Apply writes a prefab: the file
		// would lose its systems, its name, its input layer and its time.
		static std::string open_refusal(const scn::prefab_desc& loaded);
		void close() override;

		bool is_open() const override { return m_open; }
		// The working copy differs from what the file holds (or was last written as).
		bool is_dirty() const override { return m_open && m_dirty; }
		std::string_view kind() const override { return "prefab"; }
		const std::string& title() const override { return m_prefab_name; }
		// What the window shows: the name, with "[*]" while there are unapplied edits.
		std::string display_title() const { return is_dirty() ? m_prefab_name + " [*]" : m_prefab_name; }
		const res::tag& source() const override { return m_source_tag; }
		// Moves with every edit and every revert.
		std::uint64_t generation() const override { return m_generation; }
		// Moves when the working copy is replaced as a whole (open, revert): pointers into its nodes are stale after that.
		std::uint64_t working_replaced() const { return m_replaced; }

		// Apply: writes the working copy over the prefab's file (see save()).
		bool can_save() const override { return m_open; }
		// Apply. Refuses, writing nothing, while the project may not be written, in Play (edits_locked), when the file is of
		// a lower layer or changed on disk since it was read, and when the file cannot be checked; on success the preview's
		// source is signalled as changed (the levels that use the prefab reload it) and the working copy is the save point.
		save_result save() override;
		// The file written whole, without `__parent`: a variant whose edits no layer over its base can say (the last Apply was refused
		// with `layer_refused()`). A person's choice only; the file then stops following its base.
		save_result save_without_base();
		bool layer_refused() const { return m_layer_refused; }
		// Why Apply is off right now (empty: it can be pressed): Play, a file of a lower layer, a project that may not be written.
		std::string apply_blocker() const;
		bool edits_locked() const override { return m_locked && m_locked(); }
		void bind_events(editor_events* events) override { m_events = events; }

		// The file changed on disk while the working copy has edits (a clean copy takes the new file by itself): Apply is
		// refused until reload() or overwrite().
		bool changed_on_disk() const { return m_open && m_disk.changed(); }
		// The edits were made over another file than the one on disk (a restored autosave): the flag of changed_on_disk() is set
		// and stays until a reload or an overwrite.
		void raise_conflict();
		// Takes the file as it is now and drops the edits (like revert()). The error text, empty when it worked.
		std::string reload() { return revert(); }
		// Keeps the edits and writes them over the file as it is now.
		save_result overwrite();

		// The bytes Apply would write for the working copy (#1186); nothing is written, nothing changes.
		autosave_snapshot autosave_capture() const override;
		// code_version_of the file as the document read or wrote it; disk_state::unknown_version after raise_conflict.
		const std::string& disk_version() const { return m_disk_version; }

		// Where the project's desc files are (the checks of an Apply); without it nothing can be written.
		void set_files(desc_file_layout files) { m_files = std::move(files); }
		// Play runs: the prefab cannot be edited or applied.
		void set_lock_source(std::function<bool()> locked) { m_locked = std::move(locked); }

		// The working copy; null while the document is closed.
		const scn::prefab_desc* working() const { return m_working.get(); }
		// Changes the working copy: `change` gets it and says whether it changed anything; the preview follows (reconcile by
		// node id), the document is dirty when the result differs from the file. False: closed, locked, or nothing changed.
		// One record of the undo history, `label` by `origin`; nothing is recorded when the copy ends as it began.
		bool edit(const std::function<bool(scn::prefab_desc&)>& change, std::string label = "Edit prefab", cmd::origin origin = cmd::origin::ui());
		// A node of the working copy by its node ids from the root (empty path: the root); null when the document is closed,
		// locked (Play) or the path leads nowhere. The Inspector changes it in place, then calls notify_edited().
		scn::prefab_desc::prefab_node* working_node(const std::vector<std::uint64_t>& path);
		// The copy was changed through working_node(): the preview follows and the dirty mark is judged again. Everything changed
		// since the last record is one record, so a drag that changed the node many times is one undo step. False: closed or locked.
		bool notify_edited(std::string label = "Edit node", cmd::origin origin = cmd::origin::ui());
		// Undo and redo of the history; refused while locked (Play) and when there is nothing to do. Edits made in place and not yet
		// announced become a record first.
		bool undo() override;
		bool redo() override;
		std::optional<history_entry> next_undo_entry() const override;
		std::optional<history_entry> next_redo_entry() const override;
		const document_history& history() const { return m_history; }
		// Revert: the working copy comes from the file again (fresh bytes, not the cache), the preview follows. The error
		// text, empty when it worked; nothing changes on an error.
		std::string revert();

		entt::registry* get_registry();
		// Once after an open, as soon as the geometry of the preview's meshes is there: puts the camera where they fill its
		// view. Nothing if the camera was moved before that. The panel calls it in every frame it shows the preview.
		void frame_content();
		const std::string& prefab_name() const { return m_prefab_name; }
		const res::tag& source_tag() const { return m_source_tag; }
		// The preview is the only context of its own set; the panel binds its input to this target.
		const std::string& set_name() const { return m_set_name; }
		// The tag the preview is assembled under: its own per open, so another open prefab never shares it.
		const std::string& working_tag() const { return m_working_tag; }
		static constexpr std::string_view context_name() { return CONTEXT_NAME; }

		static constexpr std::string_view RT_COLOR = "memory://__prefab_camera_rt";
		static constexpr std::string_view RT_DEPTH = "memory://__prefab_depth_rt";
		static constexpr std::string_view RT_TP_ACCUM = "memory://__prefab_tp_accum_rt";
		static constexpr std::string_view RT_TP_REVEAL = "memory://__prefab_tp_reveal_rt";

	private:
		void inject_camera(entt::registry& reg);
		// The bytes the working copy would be written as (the adapter's form: header, references, pretty JSON).
		std::vector<std::byte> working_bytes() const;
		save_result save_with(bool without_base);
		// The same state as a string for the dirty test; no references are resolved, no file is read.
		std::string working_form() const;
		// Returns the copy's form as `source` holds it: not working_form() when records of its prefab instances were moved to the
		// current versions of their types (#1255), which leaves the copy edited.
		std::string take_from(const scn::prefab_desc& source);
		void sync_preview();
		// Records what the copy became since the last record; false when it did not differ.
		bool record_edit(std::string label, const cmd::origin& origin);
		void restart_history();
		void history_replace(const prefab_snapshot& snapshot);
		void on_source_changed(const res::tag& changed);
		void announce();

		editor_services& m_services;
		editor_events* m_events = nullptr;
		desc_file_layout m_files;
		std::function<bool()> m_locked;
		std::unique_ptr<scn::prefab_desc> m_working;
		entt::entity m_root = entt::null;
		std::string m_saved_form;
		// code_version_of the file's bytes when it was read or last written: an Apply refuses a file that is not this.
		std::string m_disk_version;
		std::uint64_t m_generation = 0;
		std::uint64_t m_replaced = 0;
		disk_state m_disk;
		bool m_lower_layer = false;
		source_watch m_watch;
		document_history m_history;
		// The copy as the last record (or the open, the revert) left it, and its form: what the next record is made against.
		prefab_snapshot m_committed;
		std::string m_committed_form;

		res::tag m_source_tag;
		std::string m_prefab_name;
		std::string m_set_name;
		bool m_open = false;
		bool m_dirty = false;
		bool m_layer_refused = false;
		editor_camera_state m_camera_state;
		bool m_frame_pending = false;

		// The tag the working copy is assembled under: one per open, so several prefab documents never share it (#1185).
		static constexpr std::string_view k_working_tag_base = "memory://editor/__prefab_working";
		std::string m_working_tag;
		static constexpr std::string_view CONTEXT_NAME = "__prefab_preview";
	};
}
