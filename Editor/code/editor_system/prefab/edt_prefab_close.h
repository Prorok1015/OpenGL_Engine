#pragma once
#include "edt_prefab_document.h"
#include <snk/editor/edt_dialog_service.h>
#include <snk/editor/edt_document_manager.h>
#include <functional>
#include <string>
#include <vector>

namespace edt
{
	// What the prefab editor's buttons show: no ImGui, so a test can look at it.
	struct prefab_toolbar_state
	{
		bool apply_enabled = false;
		// Why Apply is off, empty when it is on or when nothing is edited.
		std::string apply_hint;
		bool revert_enabled = false;
	};
	prefab_toolbar_state toolbar_state_of(const prefab_document& prefab);

	// The ports of closing a prefab document that may have unapplied edits (the editor wires the dialog service in).
	struct prefab_close_ports
	{
		// Asks Save / Discard / Cancel and calls the answer back.
		std::function<void(std::function<void(unsaved_choice)>)> ask;
		// Applies the document.
		std::function<save_result()> apply;
		// Shown when Apply failed (the document stays open).
		std::function<void(const std::string& error)> report_failure;
	};

	// A clean document closes (proceed) at once. A dirty one asks: Cancel and a failed Save leave it open, Save (applied) and
	// Discard proceed.
	void close_prefab_with_question(bool dirty, const prefab_close_ports& ports, std::function<void()> proceed);

	// The windows opened under the document `parent` (its instance materials, at any depth) that have unsaved edits: they go with it when it closes.
	std::vector<document_id> dirty_windows_under(document_manager& documents, document_id parent);

	// Closing asks when the document itself or one of the windows under it has unsaved edits.
	inline bool close_asks(bool document_dirty, const std::vector<document_id>& dirty_windows) { return document_dirty || !dirty_windows.empty(); }

	// Saves every dirty window under `parent` (into the working copy of a prefab, one step of its history each); the first refusal stops it and
	// says which window. Nothing is applied here.
	save_result save_windows_under(document_manager& documents, document_id parent);

	// The prefab part of Exit / New / Open -> Save: the windows under every open prefab are saved into the working copies first, then `apply_dirty`
	// applies the dirty prefabs (it reports its own refusals: false with no text). A window that refuses stops it with its text, for the person to see.
	save_result save_prefabs_with_their_windows(document_manager& documents, const std::function<bool()>& apply_dirty);

	// What "Save" of that question does: every dirty window under `parent` saves first (into the working copy: one step of its history each), then
	// `apply_document` runs when the document is dirty by then. The first refusal stops it and says which window.
	save_result save_windows_then_apply(document_manager& documents, document_id parent, const std::function<bool()>& document_dirty,
		const std::function<save_result()>& apply_document);
}
