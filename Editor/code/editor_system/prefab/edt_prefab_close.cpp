#include "edt_prefab_close.h"
#include <format>

edt::prefab_toolbar_state edt::toolbar_state_of(const prefab_document& prefab)
{
	prefab_toolbar_state state;
	const std::string blocker = prefab.apply_blocker();
	state.apply_enabled = blocker.empty() && prefab.is_dirty() && !prefab.changed_on_disk();
	if (!blocker.empty()) {
		state.apply_hint = blocker;
	} else if (prefab.changed_on_disk()) {
		state.apply_hint = "The file changed on disk: Reload or Overwrite first";
	}
	state.revert_enabled = prefab.is_open() && !prefab.edits_locked();
	return state;
}

void edt::close_prefab_with_question(bool dirty, const prefab_close_ports& ports, std::function<void()> proceed)
{
	if (!dirty) {
		proceed();
		return;
	}
	ports.ask([ports, proceed = std::move(proceed)](unsaved_choice choice) {
		if (choice == unsaved_choice::cancel) return;
		if (choice == unsaved_choice::save) {
			const save_result saved = ports.apply();
			if (!saved.saved) {
				if (ports.report_failure) ports.report_failure(saved.error);
				return;
			}
		}
		proceed();
	});
}

std::vector<edt::document_id> edt::dirty_windows_under(document_manager& documents, document_id parent)
{
	std::vector<document_id> dirty;
	for (const document_id link : documents.descendants_of(parent)) {
		if (const document* open = documents.find(link); open && open->is_dirty()) dirty.push_back(link);
	}
	return dirty;
}

edt::save_result edt::save_windows_under(document_manager& documents, document_id parent)
{
	for (const document_id link : dirty_windows_under(documents, parent)) {
		document* window = documents.find(link);
		if (!window) continue;
		if (const save_result saved = window->save(); !saved.saved) {
			return save_result::failure(std::format("'{}' was not saved: {}", window->title(), saved.error));
		}
	}
	return save_result::ok();
}

edt::save_result edt::save_windows_then_apply(document_manager& documents, document_id parent, const std::function<bool()>& document_dirty,
	const std::function<save_result()>& apply_document)
{
	if (const save_result windows = save_windows_under(documents, parent); !windows.saved) return windows;
	return document_dirty() ? apply_document() : save_result::ok();
}

edt::save_result edt::save_prefabs_with_their_windows(document_manager& documents, const std::function<bool()>& apply_dirty)
{
	std::vector<document_id> prefabs;
	for (previewable_document* open : documents.previews()) {
		if (dynamic_cast<prefab_document*>(open)) prefabs.push_back(open->id());
	}
	for (const document_id prefab : prefabs) {
		if (const save_result windows = save_windows_under(documents, prefab); !windows.saved) return windows;
	}
	return apply_dirty() ? save_result::ok() : save_result::failure({});
}
