#include "edt_document_toolbar_model.h"
#include "edt_forge_types.h"
#include <algorithm>
#include <format>
#include <initializer_list>
#include <utility>

namespace
{
	constexpr std::string_view k_no_changes = "no unsaved changes";

	// The first reason that holds, in the order given; empty: none.
	std::string first_reason(std::initializer_list<const std::optional<std::string>*> reasons)
	{
		for (const std::optional<std::string>* reason : reasons) {
			if (*reason) return **reason;
		}
		return {};
	}

	edt::toolbar_button make_button(edt::toolbar_button_id id, std::string label, std::string hint, bool is_default)
	{
		const bool enabled = hint.empty();
		return edt::toolbar_button{ id, std::move(label), enabled, std::move(hint), is_default };
	}

	std::string save_to_asset_label(const edt::toolbar_usages& usages)
	{
		switch (usages.state) {
		case edt::usages_state::counting: return "Save to asset (...)";
		case edt::usages_state::ready:
			return std::format("Save to asset ({} {})", usages.count, usages.count == 1 ? "user" : "users");
		case edt::usages_state::unknown: break;
		}
		return "Save to asset";
	}
}

edt::toolbar_state edt::toolbar_state_of(const toolbar_inputs& inputs)
{
	toolbar_state out;
	const std::optional<std::string> nothing_to_save = inputs.dirty || inputs.outdated
		? std::nullopt : std::optional<std::string>(k_no_changes);
	const std::optional<std::string> nothing_to_revert = inputs.dirty
		? std::nullopt : std::optional<std::string>(k_no_changes);
	const std::string revert_hint = first_reason({ &inputs.edits_locked, &nothing_to_revert });
	const std::string new_file_hint =
		first_reason({ &inputs.edits_locked, &inputs.new_file_blocker, &inputs.project_write_blocker });

	switch (inputs.context) {
	case toolbar_context::asset:
		out.buttons.push_back(make_button(toolbar_button_id::save, "Save",
			first_reason({ &inputs.edits_locked, &inputs.source_write_blocker, &nothing_to_save }), true));
		out.buttons.push_back(make_button(toolbar_button_id::revert, "Revert", revert_hint, false));
		break;
	case toolbar_context::instance:
		out.buttons.push_back(make_button(toolbar_button_id::save_to_instance, "Save to instance",
			first_reason({ &inputs.edits_locked, &inputs.parent_write_blocker, &nothing_to_save }), true));
		// While the users are counted the button stays on: pressing it waits for the count, the window never blocks.
		// A clean window still has the record's value to move into the file.
		if (inputs.offers_save_to_asset) {
			toolbar_button to_asset = make_button(toolbar_button_id::save_to_asset, save_to_asset_label(inputs.usages),
				first_reason({ &inputs.edits_locked, &inputs.asset_write_blocker }), false);
			if (to_asset.enabled) to_asset.hint = k_save_to_asset_note;
			out.buttons.push_back(std::move(to_asset));
		}
		if (inputs.offers_save_as_new) {
			out.buttons.push_back(make_button(toolbar_button_id::save_as_new, "Save as new...", new_file_hint, false));
		}
		out.buttons.push_back(make_button(toolbar_button_id::revert, "Revert", revert_hint, false));
		break;
	case toolbar_context::orphan:
		// The link no longer knows whose file it was (EPIC-82 8.2): it never writes the asset's file.
		if (inputs.offers_save_as_new) {
			out.buttons.push_back(make_button(toolbar_button_id::save_as_new, "Save as new...", new_file_hint, true));
		}
		out.buttons.push_back(toolbar_button{ toolbar_button_id::discard, "Discard", true,
			"Drops the edits and closes the window", false });
		break;
	}
	return out;
}

const edt::toolbar_button* edt::default_button(const toolbar_state& state)
{
	const auto found = std::ranges::find(state.buttons, true, &toolbar_button::is_default);
	return found != state.buttons.end() ? &*found : nullptr;
}

const edt::toolbar_button* edt::find_button(const toolbar_state& state, toolbar_button_id id)
{
	const auto found = std::ranges::find(state.buttons, id, &toolbar_button::id);
	return found != state.buttons.end() ? &*found : nullptr;
}

std::optional<std::string> edt::save_to_asset_question(std::string_view asset, std::size_t count,
	std::span<const std::string> first_files)
{
	if (count <= 1) return std::nullopt;
	std::string text = std::format("Save the edit into '{}'? It changes the asset for all {} files that use it:",
		forge::escaped_text(asset, 512), count);
	const std::size_t shown = std::min({ first_files.size(), count, k_confirmation_files });
	for (std::size_t i = 0; i < shown; ++i) text += "\n  " + forge::escaped_text(first_files[i], 256);
	if (count > shown) text += std::format("\n  ... and {} more", count - shown);
	text += "\n\n";
	text += k_save_to_asset_note;
	return text;
}
