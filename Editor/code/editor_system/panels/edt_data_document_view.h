#pragma once
#include "edt_document_toolbar_model.h"
#include <snk/editor/edt_document.h>
#include <optional>
#include <string>
#include <string_view>

namespace edt
{
	class data_document;

	// What the window of a data document shows besides its fields (no ImGui, unit-tested).
	struct data_document_status
	{
		std::string label;     // "game (test.config)": the file's name and its type
		std::string path;      // res://config/game.desc
		std::string parents;   // the paths of what the file inherits from, nearest first, comma separated; empty: nothing
		// The parents whose unsaved edits the window shows as inherited (#1574), comma separated; empty: none.
		std::string unsaved_parents;
		bool dirty = false;
		// The file is of an older version and was migrated in memory (S56-6): saving writes the new one, after a question.
		bool migrated = false;
		std::string migration_note; // the badge: empty unless migrated
		std::string migration_details; // what the steps warned about, one per line; empty: nothing
		bool can_save = false;
		bool changed_on_disk = false;
		std::string chain_problem;
		std::string history_problem;
		// An embedded value whose record in its owner is no longer the one it read: its save is refused until it is read again.
		bool record_changed = false;
		// The prefab whose import wrote the file (#1995); empty: the person's own.
		std::string imported_from;
	};

	// "Outdated file: v1 -> v2. Opened migrated in memory; the file is not changed until you save, and saving writes v2." With
	// `project_migration` (the editor has a project migration to point to) the badge names it too.
	// `nested_outdated`: the root is current and only objects typed inside the file are older.
	std::string migration_note_text(int file_version, int current_version, bool nested_outdated, bool project_migration);

	// `project_migration`: Project > Migrate Project exists (UI of #761); until then the badge does not point to it.
	data_document_status status_of(const data_document& document, bool project_migration = false);

	// The toolbar of a data window (EPIC-82, #1404): an `asset` link, Save + Revert. `write_blocker` is why the
	// project may not be written now (a migration). A file changed on disk keeps Save on: Save asks Reload /
	// Overwrite / Cancel.
	// `edits_locked`: why the document may not change now (Play).
	toolbar_inputs data_document_toolbar_inputs(const data_document_status& status,
		std::optional<std::string> write_blocker = std::nullopt,
		std::optional<std::string> edits_locked = std::nullopt);

	// The panel id and the ImGui window title of the window of document `id`: the label before "###" is shown, the rest
	// is the window's identity, so a renamed or retyped document keeps its place in the layout.
	std::string data_document_panel_id(document_id id);
	std::string data_document_window_title(const data_document& document, document_id id);
	// The same for a window whose name is `text` (a link's title, #1580): `<text> (<type>)###<panel id>`.
	std::string data_document_window_title(std::string_view text, std::string_view type, document_id id);
}
