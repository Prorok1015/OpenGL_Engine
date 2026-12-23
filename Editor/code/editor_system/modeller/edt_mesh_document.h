#pragma once
#include "../autosave/edt_autosave_source.h"
#include "edt_desc_file_commands.h"
#include "edt_document_parts.h"
#include "edt_mesh_bake.h"
#include "edt_mesh_history.h"
#include "edt_mesh_io.h"
#include "edt_mesh_view.h"
#include <snk/editor/edt_document.h>
#include <snk/model_codec/res_tag.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <glm/glm.hpp>
#include <entt/entt.hpp>

namespace res
{
	class resource_system;
}

namespace scn
{
	class prefab_desc;
	struct camera_component;
	struct mouse_controller_component;
}

namespace edt
{
	struct editor_services;
	class editor_events;

	// What the preview shows of the working mesh, for the window's status line.
	struct mesh_stats
	{
		std::size_t vertices = 0;
		std::size_t faces = 0;
		std::size_t triangles = 0;
		std::size_t skipped_faces = 0;
	};

	// A mesh opened for editing (EPIC-77, #1011): the working copy of an `x.poly.desc` source, the baked geometry of it that
	// the preview draws, and the save that writes both the source and the `x.geom.desc` + `x.geom.bin` pair the game loads.
	// No new file format: the files are the ones the shape tools make. A previewable_document, so the document_manager opens
	// it like the prefab editor's and Save All, the Unsaved list and the close questions see it.
	class mesh_document final : public previewable_document, public autosave_source, private mesh_history_target
	{
	public:
		explicit mesh_document(editor_services& services);
		~mesh_document() override;

		// `source` is the `x.poly.desc` or the `x.geom.desc` beside it (a geometry file without a poly file has no source to edit and
		// is refused). Closed, with last_error(), when the file cannot be read.
		void open(const res::tag& source) override;
		void close() override;
		bool is_open() const override { return m_open; }
		const std::string& last_error() const { return m_error; }

		std::string_view kind() const override { return "mesh"; }
		const std::string& title() const override { return m_title; }
		std::string display_title() const { return is_dirty() ? m_title + " [*]" : m_title; }
		const res::tag& source() const override { return m_poly_tag; }
		const res::tag& geometry_file() const { return m_geometry_tag; }
		std::uint64_t generation() const override { return m_generation; }

		// The edits are not at the source's file, or a save wrote the source and not yet the geometry.
		bool is_dirty() const override { return m_open && (m_dirty || m_geometry_stale); }
		bool can_save() const override { return m_open; }
		// Writes the source, then the geometry. Refuses, writing nothing, while the project may not be written, in Play, for a file
		// of a lower layer or of the open level, for a file changed on disk since it was read and for a mesh with no triangle. When the
		// source was written and the geometry was not, the document stays dirty and geometry_stale() says what the game still loads.
		save_result save() override;
		// The source's bytes Save would write (#1186): the poly file only, the geometry pair is derived from it.
		autosave_snapshot autosave_capture() const override;
		// code_version_of the file as the document read or wrote it; disk_state::unknown_version after raise_conflict.
		const std::string& disk_version() const { return m_disk_version; }
		bool edits_locked() const override { return m_locked && m_locked(); }
		void bind_events(editor_events* events) override { m_events = events; }

		// A save wrote the source and not the geometry: the game loads the old geometry until the next Save works.
		bool geometry_stale() const { return m_open && m_geometry_stale; }
		// The text of the Problems row for that case; empty when the geometry is current.
		const std::string& stale_geometry_message() const { return m_stale_message; }

		// A geometry file is there and is not the bake of the source as the file holds it (found when the source was read: a Discard or a
		// crash between the two writes, or another mesh's file). Save refuses to write over it; overwrite_geometry() does.
		bool geometry_mismatch() const { return m_open && m_geometry_mismatch; }
		const std::string& geometry_mismatch_message() const { return m_mismatch_message; }
		// Save, replacing a geometry file that is not the bake of the source: the person's decision (the window's "Overwrite geometry").
		// Also writes the geometry alone when only the file is out of date.
		save_result overwrite_geometry();

		bool changed_on_disk() const { return m_open && m_disk.changed(); }
		// The edits were made over another file than the one on disk (a restored autosave): the flag of changed_on_disk() is set
		// and stays until a reload or an overwrite.
		void raise_conflict();
		// Takes the source as the file holds it now and drops the edits. The error text, empty when it worked.
		std::string revert();
		std::string reload() { return revert(); }
		// Keeps the edits and writes them over the file as it is now.
		save_result overwrite();

		void set_files(desc_file_layout files) { m_files = std::move(files); }
		void set_lock_source(std::function<bool()> locked) { m_locked = std::move(locked); }
		// How the geometry pair is written; empty text is success. Null: mesh::write_mesh_geometry. The tests put a failing one here.
		using geometry_writer = std::function<std::string(res::resource_system&, const res::tag&, const rnd::geometry_desc&)>;
		void set_geometry_writer(geometry_writer writer) { m_write_geometry = std::move(writer); }

		// The working mesh; read-only. Null while closed.
		const mesh::poly_mesh* working() const { return m_open ? &m_working.mesh : nullptr; }
		// What the window shows and picks of the working mesh (mode, selection, hover, x-ray). Editor state: not saved, not an edit.
		mesh::mesh_view& view() { return m_view; }
		// Changes the working mesh: `change` gets it and says whether it changed anything. The preview follows. False: closed,
		// locked, or `change` returned false (the mesh is put back as it was before the call, whatever it did).
		// One record of the undo history, labelled and by `origin`: the moves of vertices, or the whole mesh before and after when anything else changed. The
		// selection at the time comes back with an undo or a redo. Refused during a gesture.
		bool edit(const std::function<bool(mesh::poly_mesh&)>& change, std::string label = "Edit mesh", cmd::origin origin = cmd::origin::ui());

		// A gesture (a drag of the gizmo): its edits show at once but are one record, made when it ends. `begin_gesture` is refused while another runs, while
		// the document is closed or locked.
		bool begin_gesture(std::string label, cmd::origin origin = cmd::origin::ui());
		// Changes the working mesh as `edit` does, without a record; the dirty mark is exact only when the gesture ends. False: no gesture, or `change` returned false (the mesh is put back as it was
		// before the call, as with `edit`).
		bool gesture_edit(const std::function<bool(mesh::poly_mesh&)>& change);
		// Records the gesture as one change; false (and nothing recorded) when the mesh is as it was at the start.
		bool end_gesture();
		// Puts the mesh back as it was at the start of the gesture.
		void cancel_gesture();
		bool gesture_active() const { return m_gesture.has_value(); }

		// Undo and redo of the history (EPIC-77 M4); refused while Play runs, while a gesture runs and when there is nothing to do.
		bool undo() override;
		bool redo() override;
		std::optional<history_entry> next_undo_entry() const override;
		std::optional<history_entry> next_redo_entry() const override;
		const document_history& history() const { return m_history; }

		// The tag the preview's mesh node draws: the working mesh baked, stored in memory and signalled on every change.
		const res::tag& preview_geometry() const { return m_preview_tag; }
		// Empty when the working mesh bakes to something that can be drawn and saved; else why not (no triangles).
		const std::string& preview_problem() const { return m_preview_problem; }
		const mesh_stats& stats() const { return m_stats; }

		// The preview's world: its own set, the camera that draws into render_target(), one node with the mesh. Null / empty where no
		// context manager exists (tests of the document alone).
		entt::registry* registry();
		const std::string& set_name() const { return m_set_name; }
		static constexpr std::string_view context_name() { return "__mesh_preview"; }
		const std::string& render_target() const { return m_rt_color; }
		// The resource the preview world was made from (given up with it).
		const res::tag& world_template() const { return m_world_tag; }
		scn::camera_component* camera();
		// The camera's controller: the window turns its input off while a selection gesture runs.
		scn::mouse_controller_component* camera_controller();
		// The preview camera's view-projection as the renderer builds it for the size the camera draws this frame (the picking and the
		// overlay need the same matrix); nullopt without a preview or while the camera is parked (size zero).
		std::optional<glm::mat4> view_projection();
		// The window stops showing this document: its camera draws nothing until it is shown again.
		void park_camera();
		// The render targets of the preview's camera and the template of its world are given up when the document closes: this takes the
		// target tags (the renderer owns the textures, the document does not know it).
		using targets_release = std::function<void(const std::vector<res::tag>&)>;
		void set_targets_release(targets_release release) { m_release_targets = std::move(release); }
		// The game layer goes: the preview world (a set of the context manager) is dropped, the working copy and its edits stay; after it
		// the world is made again in the new layer.
		void release_preview_world();
		void rebuild_preview_world();
		// What the Overwrite geometry question says: the files it writes and, when the geometry file is not the bake of the source, that it is replaced.
		std::string overwrite_geometry_question() const;

	private:
		entt::entity camera_entity();
		mesh::poly_mesh& history_mesh() override { return m_working.mesh; }
		void history_replace(const mesh::poly_mesh& mesh, const std::optional<mesh::shape_params>& generator) override;
		void history_applied(const mesh::mesh_selection& selection) override;
		mesh_history_target& history_target() { return *this; }
		bool record_change(const mesh::poly_mesh& before, const std::optional<mesh::shape_params>& generator_before, const mesh::mesh_selection& selection_before,
			std::string label, const cmd::origin& origin);
		save_result save_impl(bool replace_foreign_geometry);
		void check_geometry_match();
		void open_preview_world();
		void close_preview_world();
		// The render targets and the world template, once they were named (also of a world that failed or is parked).
		void release_preview_resources();
		void sync_preview_node();
		bool load_source(std::string& error);
		void rebake();
		// The text of the file; empty, with `why` said, when a position is not a finite number (#1650).
		std::string working_text(std::string* why = nullptr) const;
		void announce();
		void on_source_changed(const res::tag& changed);
		std::string geometry_file_problem(bool replace_foreign_geometry) const;

		editor_services& m_services;
		editor_events* m_events = nullptr;
		desc_file_layout m_files;
		std::function<bool()> m_locked;
		geometry_writer m_write_geometry;
		targets_release m_release_targets;

		mesh::poly_mesh_desc m_working;
		document_history m_history;
		struct gesture_state
		{
			mesh::poly_mesh mesh;
			std::optional<mesh::shape_params> generator;
			mesh::mesh_selection selection;
			std::string label;
			cmd::origin origin;
		};
		std::optional<gesture_state> m_gesture;
		mesh::mesh_view m_view;
		mesh::baked_mesh m_baked;
		mesh_stats m_stats;
		std::string m_preview_problem;
		res::tag m_poly_tag;
		res::tag m_geometry_tag;
		res::tag m_preview_tag;
		std::string m_title;
		std::string m_error;
		std::string m_saved_text;
		std::string m_disk_version;
		std::string m_stale_message;
		std::uint64_t m_generation = 0;
		source_watch m_watch;
		bool m_open = false;
		bool m_dirty = false;
		bool m_geometry_stale = false;
		disk_state m_disk;
		bool m_geometry_mismatch = false;
		std::string m_mismatch_message;

		std::uint64_t m_serial = 0;
		std::string m_set_name;
		std::string m_rt_color;
		std::string m_rt_depth;
		std::string m_rt_accum;
		std::string m_rt_reveal;
		std::string m_working_tag;
		res::tag m_world_tag;
		std::unique_ptr<scn::prefab_desc> m_preview_prefab;
		entt::entity m_root = entt::null;
		bool m_has_world = false;
	};
}
