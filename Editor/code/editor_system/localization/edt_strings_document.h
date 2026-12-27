#pragma once
#include "edt_strings_model.h"

#include <snk/editor/edt_document.h>
#include <snk/editor/edt_editor_events.h>
#include "../autosave/edt_autosave_source.h"
#include <snk/model_codec/res_tag.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <cstddef>
#include <span>
#include <string>
#include <vector>

namespace desc { class desc_system; }
namespace res { class resource_system; }

namespace edt
{
	struct desc_file_layout;

	// The string tables of the project as one document (EPIC-76 US-76-H): one history, saved together.
	class strings_document : public document, public autosave_source
	{
	public:
		struct ports
		{
			res::resource_system& resources;
			const desc::desc_system& descs;
			std::function<desc_file_layout()> layout;
			// The file is open with unsaved changes elsewhere.
			std::function<bool(const res::tag&)> edited_elsewhere = {};
		};

		explicit strings_document(ports from);
		~strings_document() override;

		// Reads the tables; the history is gone. Empty, or why they cannot be read.
		std::string reload();
		const strings_model& model() const { return m_model; }
		std::string set(std::string_view language, const std::string& key, std::size_t form, const std::string& text);
		// What the open cell holds, told at every change of it. It is part of the document from then on: save, undo, redo
		// and the questions of unsaved edits take it in first, whether or not the field was left.
		void type(std::string_view language, const std::string& key, std::size_t form, const std::string& text);
		// Records what was typed as an edit. Empty, or why it was refused (it is dropped then).
		std::string flush();
		// The typing is taken back (Esc).
		void drop_typed();
		// Moves when a string may read otherwise; typing in a cell moves the generation alone.
		std::uint64_t revision() const { return m_revision; }
		std::string add_key(const std::string& key, const std::string& base_text, bool plural, const res::tag& table);
		// A key changed both here and on disk.
		struct clash
		{
			res::tag file;
			std::string key;
			std::optional<loc::string_entry> mine;
			std::optional<loc::string_entry> disk;
			bool operator==(const clash&) const = default;
		};
		// Which side the person chose, and for which clashes: the choice holds for those alone.
		struct answer
		{
			bool mine_wins = false;
			std::vector<clash> asked;
		};
		struct merged
		{
			// Not empty: nothing was taken in.
			std::string error;
			// Not empty: nothing was taken in, the person has to choose.
			std::vector<clash> clashes = {};
			// Where the edits no table takes now were written.
			std::string left_out_file = {};
		};
		// Writes the texts in full outside the tables and says where; empty when it cannot.
		using left_out_writer = std::function<std::string(const std::vector<std::string>&)>;
		// Reads the tables again and puts the unsaved edits on top of them, key by key; no table is written.
		merged keep_edits(const std::optional<answer>& answered, const left_out_writer& write_left_out);
		// A table changed on disk while there are unsaved edits: the person reloads or keeps the edits.
		bool conflicted() const { return m_conflicted; }
		// Empty, or why the last reading of the tables on its own failed; what is shown is from before.
		const std::string& reload_error() const { return m_reload_error; }
		struct restored
		{
			// Not empty: nothing was taken in.
			std::string error;
			// The keys that did not go in, with the whole text that was to be restored: one entry each.
			std::vector<std::string> left_out;
			// The document's autosave with the record in it; empty when `error` says there is none to keep.
			std::vector<std::byte> content = {};
		};
		// Takes an autosave of another run in as one step of undo; nothing is written. What did not go in stays in this
		// document's own autosave until it is saved or its edits are dropped.
		restored restore(std::span<const std::byte> bytes);
		autosave_snapshot autosave_capture() const override;
		bool captures_during_gesture() const override { return true; }
		// Once a frame: takes what changed on disk, when nothing is unsaved.
		void tick();

		std::string_view kind() const override { return "strings"; }
		const std::string& title() const override { return m_title; }
		const res::tag& source() const override { return m_manifest; }
		bool is_dirty() const override { return m_model.dirty() || typed_differs(); }
		// The file has edits that are not saved, or what is typed goes into it. Records nothing.
		bool has_unsaved(const res::tag& file) const;
		// Empty, or why the cell cannot be edited: its table, or that table open with edits elsewhere.
		std::string read_only_reason(std::string_view language, const std::string& key) const;
		std::uint64_t generation() const override { return m_generation; }
		bool can_save() const override { return true; }
		save_result save() override { return write(); }
		bool undo() override;
		bool redo() override;
		std::optional<history_entry> next_undo_entry() const override;
		std::optional<history_entry> next_redo_entry() const override;
		void bind_events(editor_events* events) override { m_events = events; }

	private:
		struct typed_cell
		{
			std::string language;
			std::string key;
			std::size_t form = 0;
			std::string text;
		};

		bool typed_differs() const;
		save_result write();
		bool remove_table(const res::tag& file);
		// The project as the files have it now, not as the resource cache last saw the manifest.
		std::string read_project(strings_exchange::project_tables& project, std::vector<res::tag>& read_only);
		std::string manifest_text() const;
		void leave_out(const edited_string& edit);
		void changed();
		void read_again();
		void watch();
		void unwatch();
		bool differs_from_disk() const;

		ports m_ports;
		strings_model m_model;
		std::optional<typed_cell> m_typed;
		// Edits of a restored autosave that did not go in: still part of this document's autosave.
		std::vector<edited_string> m_left_out;
		res::tag m_manifest;
		std::string m_manifest_read;
		std::string m_title = "Strings";
		std::vector<res::tag> m_watched;
		editor_events* m_events = nullptr;
		std::uint64_t m_generation = 1;
		std::uint64_t m_revision = 1;
		bool m_disk_changed = false;
		bool m_manifest_changed = false;
		// The manifest changed under unsaved edits: the tables are read again once they are saved.
		bool m_manifest_stale = false;
		std::string m_reload_error;
		bool m_conflicted = false;
	};
}
