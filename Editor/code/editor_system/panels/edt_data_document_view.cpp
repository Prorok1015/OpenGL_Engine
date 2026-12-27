#include "edt_data_document_view.h"
#include "edt_data_document.h"
#include <format>
#include <utility>

std::string edt::migration_note_text(int file_version, int current_version, bool nested_outdated, bool project_migration)
{
	std::string text;
	if (file_version < current_version) {
		text = std::format("Outdated file: v{} -> v{}. Opened migrated in memory; the file is not changed until you save, and saving writes v{}.",
			file_version, current_version, current_version);
	} else {
		text = nested_outdated
			? "Outdated data: objects of older versions inside this file were migrated in memory; the file is not changed until you save, and saving writes their current versions."
			: "Opened migrated in memory.";
	}
	if (project_migration) {
		text += " Project > Migrate Project brings the whole project up to date.";
	}
	return text;
}

edt::data_document_status edt::status_of(const data_document& document, bool project_migration)
{
	data_document_status out;
	out.label = std::format("{} ({})", document.title(), document.type());
	out.path = std::string{ document.source().view() };
	for (const res::tag& parent : document.parents()) {
		if (!out.parents.empty()) out.parents += ", ";
		out.parents += parent.view();
	}
	for (const res::tag& parent : document.unsaved_parents()) {
		if (!out.unsaved_parents.empty()) out.unsaved_parents += ", ";
		out.unsaved_parents += parent.view();
	}
	out.dirty = document.is_dirty();
	out.migrated = document.migrated() && document.read_only_reason().empty();
	if (out.migrated) {
		out.migration_note = migration_note_text(document.file_version(), document.current_version(), document.nested_outdated(), project_migration);
		for (const std::string& note : document.migration_notes()) {
			if (!out.migration_details.empty()) out.migration_details += '\n';
			out.migration_details += note;
		}
	}
	out.can_save = document.can_save();
	out.changed_on_disk = document.changed_on_disk();
	out.chain_problem = document.chain_problem();
	out.history_problem = document.history_problem();
	out.record_changed = document.embedded_stale();
	out.imported_from = std::string{ document.imported_from().view() };
	return out;
}

edt::toolbar_inputs edt::data_document_toolbar_inputs(const data_document_status& status,
	std::optional<std::string> write_blocker, std::optional<std::string> edits_locked)
{
	toolbar_inputs out;
	out.edits_locked = std::move(edits_locked);
	out.context = toolbar_context::asset;
	out.dirty = status.dirty;
	out.outdated = status.migrated;
	if (write_blocker) {
		out.source_write_blocker = std::move(write_blocker);
	} else if (!status.can_save) {
		out.source_write_blocker = "the document is not open";
	} else if (status.record_changed && status.dirty) {
		out.source_write_blocker = "the level changed this value since it was read: reload the window first";
	}
	return out;
}

std::string edt::data_document_panel_id(document_id id)
{
	return std::format("data_doc:{}", id);
}

std::string edt::data_document_window_title(const data_document& document, document_id id)
{
	return std::format("{}###{}", status_of(document).label, data_document_panel_id(id));
}

std::string edt::data_document_window_title(std::string_view text, std::string_view type, document_id id)
{
	return std::format("{} ({})###{}", text, type, data_document_panel_id(id));
}
