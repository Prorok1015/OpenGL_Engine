#pragma once
#include "../autosave/edt_autosave_source.h"
#include "edt_desc_file_commands.h"
#include "edt_document_parts.h"
#include <snk/editor/edt_document.h>
#include "edt_document_history.h"
#include <snk/model_codec/res_tag.h>
#include <boost/json/object.hpp>
#include <boost/json/value.hpp>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace desc { class desc_system; class schema_registry; struct type_schema; }
namespace edt::schema_ui { struct field_origin; }
namespace res { class resource_system; }

namespace edt
{
	struct editor_services;
	struct data_document_test_access;

	struct open_result
	{
		bool opened = false;
		std::string error;
		// The file is not meant to be a data document (the open level, a type without a schema or that is no document type, a
		// file of a lower layer): nothing is wrong with it, so a double click is no reason for a warning window.
		bool unsuitable = false;

		static open_result ok() { return { true, {}, false }; }
		static open_result failure(std::string message) { return { false, std::move(message), false }; }
		static open_result not_a_document(std::string message) { return { false, std::move(message), true }; }
	};

	// A desc file of a type with a schema and is_document (EPIC-56, #791) edited as data. The document keeps what the file
	// says (`own`: __type, __parent and only the fields set there) apart from what it inherits (the chain of __parent files
	// merged as JSON), so a save writes `own` and never the flattened result of the desc adapter. Views and edits go
	// through schema_ui::compose / edit_component like the components of the Inspector.
	class data_document final : public document, public autosave_source
	{
	public:
		// `files`: where the project's desc files are (what desc.write asks before it replaces one is asked here too).
		data_document(editor_services& services, desc_file_layout files);
		~data_document() override;
		data_document(const data_document&) = delete;
		data_document& operator=(const data_document&) = delete;

		// Reads the file (fresh bytes, not the cache), migrates it in memory and follows __parent. Only a res:// file of the
		// project's own top layer that is not the open level's (read_desc_file) is taken, and a parent is literally res://
		// (what validate_desc_tree writes). A failure names the file and the JSON pointer and leaves the document closed.
		open_result open(const res::tag& file);
		bool is_open() const { return m_open; }

		// A value that lives in a record of another document (EPIC-82 8.1, #1403): `{__type, __version, __parent, own fields}`, the
		// material an instance gives a node. The document is the window's model for it, as for a file: `own` is the value, the chain of
		// __parent files is read and watched, and a save is "Save to instance": the canonical form of the value (canonical_embedded_value, the
		// references as a save writes them, a guid the owner's value had for a path kept) goes to `sink`; no file is written and `source()` is
		// empty.
		//
		// What the sink owes (the owner is the caller's, this class knows nothing of it):
		//  - `previous` is the value the owner held when this document opened it or last saved it. The sink refuses (a failed save_result) when
		//    the owner's record is not `previous` any more (undone, reloaded, edited in another window, the node deleted): a save never writes
		//    over or brings back a record it did not read.
		//  - It refuses in Play, for a file of a lower layer or of the open level, and while the project may not be written, as any write does.
		//  - It writes ONE step of the owner's history and marks the owner dirty; it must not outlive the owner (the host closes this document
		//    first), and it runs on the main thread.
		// `dirty` is by the canonical form: the same asset chosen again, or an undo and redo, is not a change.
		//
		// A limit of the references: a guid is kept for a path only from the owner's own value (`previous`), not from the scene the owner lives
		// in. For an asset the index does not know, a save of the scene can still rewrite a path written as a string into `{guid, path}` (it
		// replaces a file whose references had a guid), so the sink of a host that keeps its records in a scene file must run `write_references`
		// over its record with that scene as the replaced one (instance_material_of's sink does).
		struct embedded_value
		{
			boost::json::object value;
			std::string label;
			std::function<save_result(const boost::json::object& previous, const boost::json::object& canonical)> sink;
			// The value the owner holds now (empty `why` when it is nullopt: it is gone): what `reload()` reads, a clean link reads it when the
			// owner changed. It replaces the value, the history and the notion of "unchanged"; the sink's `previous` is the value it returns.
			// Unset: the value is read once.
			std::function<std::optional<boost::json::object>(std::string& why)> reread{};
			// Whether the owner's record is no longer the one this document last read (an undo, another window, `component.set`): the window offers Reload
			// then. Unset: never. Does not read the record again (`reread` does and takes it as read).
			std::function<bool()> stale{};
		};
		// An unreadable `__parent` does not stop the open: the value stays as it was given (after the in-memory migration), `chain_problem()`
		// says why, edits and saves are refused for as long as the parent cannot be read (also when it breaks while the document is open), and
		// a save with no edit writes nothing. The file, when it appears, is taken as any parent change is. A way out of a broken `__parent`
		// (pick another file, drop it) is #1404.
		open_result open_embedded(embedded_value from);
		bool embedded() const { return m_embedded.has_value(); }
		// The owner's record changed since this document read it (see embedded_value::stale).
		bool embedded_stale() const { return m_embedded && m_embedded->stale && m_embedded->stale(); }
		// What a save would hand to the sink, or why not (the value fails validation).
		struct embedded_form
		{
			boost::json::object value;
			std::string error;
		};
		embedded_form embedded_canonical() const;

		std::string_view kind() const override { return "data"; }
		const std::string& title() const override { return m_title; }
		const res::tag& source() const override { return m_source; }
		bool is_dirty() const override { return m_open && (m_embedded ? embedded_dirty() : differs(m_dirty, m_saved_own)); }
		std::uint64_t generation() const override { return m_generation; }
		bool can_save() const override { return m_open && m_read_only.empty(); }
		// Why nothing of the document can be changed or saved (an engine pipeline or pass, #1751); empty: it can.
		const std::string& read_only_reason() const { return m_read_only; }
		// The prefab whose import wrote this clip (#1995); invalid: the file is the person's own. Not a read-only reason:
		// the data window and desc.write still write it, the timeline and its commands refuse.
		const res::tag& imported_from() const { return m_imported_from; }
		save_result save() override;
		// What a save writes for `own` (#1186): checked (validate_desc_tree), stamped, with the references a file keeps, over a
		// file that holds `on_disk` (empty: none). Nothing is written and the document does not change; `error` names the
		// first invalid value, and then there are no bytes.
		struct save_form
		{
			boost::json::value content;
			std::vector<std::byte> bytes;
			std::string error;
		};
		save_form save_bytes(const boost::json::object& on_disk) const;
		// The same over the file as it is on disk now.
		save_form save_bytes() const;
		autosave_snapshot autosave_capture() const override;
		// code_version_of the file as the document read or wrote it; disk_state::unknown_version after raise_conflict.
		const std::string& disk_version() const { return m_version; }
		// Where document_changed goes (set by the document_manager): announced when what the document shows changed
		// without an edit of its own (a parent file was written, the file itself was changed by someone else).
		void bind_events(editor_events* events) override { m_events = events; }

		// The file was changed by someone else (an agent through desc.write, an editor, a VCS) and the document holds
		// unsaved edits, or the file is gone: save() refuses until the document is opened again. A clean document
		// reads the new file by itself.
		bool changed_on_disk() const { return m_disk.changed(); }
		// The edits were made over another file than the one on disk (a restored autosave): the flag of changed_on_disk() is set
		// and stays until a reload or an overwrite.
		void raise_conflict();
		// Reads the file again and drops the unsaved edits (the person's choice: the file changed on disk and they take
		// its version). A failure (the file is gone, no longer a data document...) names the file and leaves the document as
		// it was.
		open_result reload();
		// Writes the document over a file that changed on disk (the person's choice, never an agent's: nothing registers a
		// command for it): the version on disk is taken as the base, then the same save() runs with every check (project's
		// top layer, not the open level, validate_desc_tree, size). A refusal leaves the document as it was, still flagged.
		save_result save_over();
		// Moves when a version of the file other than the ones seen before is found on disk: a banner the person put off
		// ("Later") comes back for the next outside change, not for the same one signalled again.
		std::uint64_t disk_change_serial() const { return m_disk.serial(); }
		// Why the parents could not be read again after one of them changed (the last good ones stay shown); empty: none.
		const std::string& chain_problem() const { return m_chain_problem; }

		const std::string& type() const { return m_type; }
		// Versions (S56-6): the file was opened as it was written (`file_version`, the root's __version, none = 1) and migrated
		// in memory to the engine's (`current_version` of its type). The file is not touched until a save; a file newer than the
		// engine is not opened at all. `migrated()` holds until a save writes the new version.
		int file_version() const { return m_file_version; }
		int current_version() const { return m_current_version; }
		// The file's root is older than the engine's version of its type, or an object typed inside it is (the root is current
		// and a nested desc is not): either way a save writes other bytes than the file has.
		bool migrated() const { return m_open && (m_file_version < m_current_version || m_nested_outdated); }
		bool nested_outdated() const { return m_nested_outdated; }
		// What the steps of the migration warned about, one line each ("<type> v1 -> v2: <message>").
		const std::vector<std::string>& migration_notes() const { return m_migration_notes; }
		// Writing the new version of a migrated file asks first: until the person said yes (confirm_version_write) a save,
		// the clean ones too, is refused and says why. The yes is for one save: a save that fails, or that wrote, and a reload,
		// start over.
		bool needs_version_confirmation() const { return migrated() && m_read_only.empty() && !m_version_confirmed; }
		void confirm_version_write() { m_version_confirmed = true; }
		// The schema of the document's type (null when it is gone, e.g. the game layer that registered it was replaced).
		const desc::type_schema* schema() const;
		// The files the document inherits from, the nearest first (empty without __parent).
		const std::vector<res::tag>& parents() const { return m_parents; }
		const boost::json::object& own() const { return m_own; }
		// The values the file inherits, header keys left out (empty without __parent). What its files on disk hold:
		// a save, the canonical form of an embedded value and `is_dirty` are judged against this, and readers that
		// report the document (an agent's) take it, not the unsaved edits of an open parent.
		const boost::json::object& inherited() const { return m_inherited; }
		// What the window shows as inherited (#1574): a parent open in a document of its own with unsaved edits
		// gives those edits (`set_open_parents`), the others their files. The same as `inherited()` when no parent
		// is open so.
		const boost::json::object& shown_inherited() const { return m_shown_inherited; }
		// The chain as shown, nearest first: `parents()` unless an open parent's unsaved `__parent` leads elsewhere.
		const std::vector<res::tag>& shown_parents() const { return m_shown_parents; }
		// The parents whose unsaved edits are shown, nearest first; empty: every inherited value is from disk.
		const std::vector<res::tag>& unsaved_parents() const { return m_unsaved_parents; }
		// The unsaved `own` of the document open for a parent file (null: read the file). The host sets it; after a
		// change of such a document it calls refresh_parents.
		void set_open_parents(std::function<const boost::json::object*(const res::tag& file)> parents)
		{
			m_open_parents = std::move(parents);
		}
		// Reads the chain of parents again (their files and the open documents).
		void refresh_parents();
		// What the document has: the schema defaults with the inherited values and `own` on top / without `own`.
		boost::json::value shown() const;
		boost::json::value base() const;
		// base() over the files' chain (inherited()): what a value has to differ from to be written as own.
		boost::json::value file_base() const;

		// `draw` edits a copy of what is shown; what it changed goes into `own` as the pointers that differ from the base.
		// True when `own` changed.
		bool edit(const std::function<bool(boost::json::value& shown)>& draw);
		// Puts `value` under `key` of `own` as it is, without composing the document, so a drag over a large list stays
		// cheap. Only for a file without "__parent": what is shown there is what the file holds. `value` is not empty (edit()
		// would drop a list equal to the default). True when `own` changed, by the same comparison edit() uses.
		bool set_own_list(std::string_view key, boost::json::array value);
		// An edit made by a command (#1993): one record of its own under `label` and `origin`, after whatever was pending.
		bool edit_as(const cmd::origin& origin, std::string label, const std::function<bool(boost::json::value& shown)>& draw);
		// The groups of the history (an agent's session, document_history): a rollback undoes the group's edits of the
		// document, stopping before one that someone else's later edit is in the way of.
		std::uint64_t begin_group(std::string label, const cmd::origin& origin);
		void end_group(std::uint64_t group) { m_history.end_group(group); }
		// The problems of a value of this document's type, one text each; a rollback stops before a step whose result
		// would have more of one than the document has now.
		using state_problems = std::function<std::vector<std::string>(const boost::json::object& value)>;
		rollback_result rollback_group(std::uint64_t group, const state_problems& problems = {});
		// Set while rollback_group runs; asked by the history's changes.
		const state_problems* rollback_problems() const { return m_rollback_problems; }
		std::uint64_t open_group(const cmd::origin& origin) const { return m_history.open_group(origin); }
		// Moves when the file is read again: the history, and the groups in it, start over.
		std::uint64_t loads() const { return m_loads; }
		// The same with where each value comes from (S56-7): `draw` puts the origin in its schema_ui::context for the marks
		// of the fields, and a reset or an unset the person asks for goes into the same edit (one record of the history). An edit
		// still pending when a reset is asked for is recorded first, so the reset is a record of its own.
		bool edit_marked(const std::function<bool(boost::json::value& shown, const schema_ui::field_origin& origin)>& draw);
		// Puts a state of `own` back (the history's undo and redo); the document is dirty when it differs from the saved
		// one. False, and nothing changed, for an `own` of another __type or __parent: what the document inherits would
		// not follow it.
		bool restore_own(boost::json::object own);

		// For the history's changes: the state their patches apply to, and `own` becoming what a change reached (throws
		// when restore_own refuses it).
		const boost::json::object& history_state() const { return m_history_state; }
		void put_history_state(boost::json::object state);

		// Undo history (S56-5): what each edit changed of `own`, one record per edit of the person. An edit
		// is applied at once, and recorded when the window says no widget is active any more (commit_pending), so dragging
		// a value is one record. next_undo_entry/undo/redo, save, a reload and the loss of the window's focus all commit what
		// is pending first: an edit in the middle of a drag is neither lost nor folded into the next one. A load of the file
		// (open, reload, a clean document reading an outside change) is a boundary: the history starts again.
		bool undo() override;
		bool redo() override;
		std::optional<history_entry> next_undo_entry() const override;
		std::optional<history_entry> next_redo_entry() const override;
		// What an edit of one field means for others (a material's shader and the defines of its maps): called before the
		// pending edit is recorded, with what was shown before it; what it changes in `shown` goes into the same record.
		using commit_follower = std::function<bool(const boost::json::value& before, boost::json::value& shown)>;
		void set_commit_follower(commit_follower follower) { m_follower = std::move(follower); }
		// Writes the edits made since the last record as one record; nothing when there are none.
		void commit_pending();
		// The same under `label` ("Set Diffuse texture") instead of the one made from the changed fields.
		void commit_pending(std::string label);
		// `own` differs from the last record (an edit the history has not taken yet).
		bool has_pending_edit() const;
		const document_history& history() const { return m_history; }
		// Why the last undo or redo could not be applied; empty: it could.
		const std::string& history_problem() const { return m_history_problem; }

	private:
		friend struct data_document_test_access;

		// Records the step from `before` to `after` (what commit_pending does with the pending edit).
		void record_change(const boost::json::object& before, const boost::json::object& after, std::string label = {},
			const cmd::origin& origin = cmd::origin::ui());

		void report_refused(std::string_view step);

		struct loaded
		{
			boost::json::object own;
			boost::json::object inherited;
			std::string type;
			std::string version;
			std::vector<res::tag> parents;
			int file_version = 1;
			int current_version = 1;
			bool nested_outdated = false;
			std::string read_only;
			std::vector<std::string> notes;
			std::vector<boost::json::object> layers;
		};

		open_result load(const res::tag& file, loaded& out) const;
		// `unsaved` non-null: a parent open with unsaved edits is taken from its document and listed there.
		open_result resolve_chain(const res::tag& file, const boost::json::object& own, const std::string& type,
			boost::json::object& inherited, std::vector<res::tag>& parents, std::vector<boost::json::object>& layers,
			std::vector<res::tag>* unsaved = nullptr) const;
		// Brings the shown chain in step with the files' one and the open parents; true when what is shown changed.
		// `files_changed`: the files' chain was just read again, so the shown one is taken from it even when no
		// parent is open.
		bool refresh_shown_chain(bool files_changed);
		void apply(const res::tag& file, loaded&& state);
		void watch_files();
		void sync_watches(const std::vector<res::tag>& wanted);
		// Asks whose import wrote the file again; true: the answer changed.
		bool refresh_import();
		res::tag import_record() const;
		void unwatch_files();
		void on_changed(const res::tag& tag);
		void announce() const;
		// The parent of an embedded value cannot be read now: nothing is edited or written over it.
		bool embedded_unreadable() const { return m_embedded && !m_chain_problem.empty(); }
		bool embedded_dirty() const;
		struct comparison
		{
			std::uint64_t generation = 0;
			bool differs = false;
		};
		// Whether `own` differs from `other`, worked out once a generation: a window asks several times a frame.
		bool differs(std::optional<comparison>& held, const boost::json::object& other) const;
		// `own` is what the history records and the document saved up to now: forgets what was worked out from the old one.
		void commit_to_own();
		// The canonical form of `own` over what the parents give now, without the validation of a save.
		boost::json::object embedded_canonical_of(const boost::json::object& own) const;
		save_result write(bool over);
		save_result write_checked(bool over);
		open_result read_file(const res::tag& file, boost::json::object& out, std::string& version, desc_file_read* checks = nullptr,
			loaded* migration = nullptr) const;

		editor_services& m_services;
		desc_file_layout m_files;
		res::tag m_source;
		std::string m_title;
		std::string m_type;
		boost::json::object m_own;
		boost::json::object m_saved_own;
		// `own` as of the last history record (or the load): what the next record's `before` is.
		boost::json::object m_committed_own;
		// `own` as the history's records left it: what their patches apply to. A save does not change it.
		boost::json::object m_history_state;
		std::string m_history_problem;
		document_history m_history;
		boost::json::object m_inherited;
		// code_version_of the bytes `own` was read from or last written as: a save refuses a file that is not this.
		std::string m_version;
		std::uint64_t m_generation = 0;
		mutable std::optional<comparison> m_dirty;
		mutable std::optional<comparison> m_pending;
		std::uint64_t m_loads = 0;
		const state_problems* m_rollback_problems = nullptr;
		bool m_open = false;
		std::string m_read_only;
		res::tag m_imported_from;
		disk_state m_disk{ disk_serial::per_version };
		std::string m_chain_problem;
		std::vector<res::tag> m_parents;
		bool m_nested_outdated = false;
		int m_file_version = 1;
		int m_current_version = 1;
		std::vector<std::string> m_migration_notes;
		bool m_version_confirmed = false;
		// What each parent file sets (header keys out), nearest first, in step with m_parents: where an inherited value comes from.
		std::vector<boost::json::object> m_parent_layers;
		// The chain as shown (#1574): m_inherited, m_parents and m_parent_layers with open parents' unsaved edits.
		boost::json::object m_shown_inherited;
		std::vector<res::tag> m_shown_parents;
		std::vector<boost::json::object> m_shown_layers;
		std::vector<res::tag> m_unsaved_parents;
		std::function<const boost::json::object*(const res::tag&)> m_open_parents;
		commit_follower m_follower;
		void follow_pending();
		editor_events* m_events = nullptr;
		struct embedded_state
		{
			std::function<save_result(const boost::json::object&, const boost::json::object&)> sink;
			std::function<std::optional<boost::json::object>(std::string&)> reread;
			std::function<bool()> stale;
			// Stands for the file in what the chain reader names and avoids (a parent that is this very value).
			res::tag origin;
			// What the owner holds: the value as given at open, the canonical one handed over by the last save.
			boost::json::object owner_value;
			// Its canonical form: what `own` is compared with to say the document is dirty.
			boost::json::object saved_canonical;
			mutable std::optional<bool> dirty_cache;
			mutable std::uint64_t dirty_cache_generation = 0;
			mutable std::optional<bool> pending_cache;
			mutable std::uint64_t pending_cache_generation = 0;
		};
		std::optional<embedded_state> m_embedded;
		// The resource system the watchers are on (the base one, which outlives every document) and what is watched.
		res::resource_system* m_watching = nullptr;
		std::vector<res::tag> m_watched;
	};
}
