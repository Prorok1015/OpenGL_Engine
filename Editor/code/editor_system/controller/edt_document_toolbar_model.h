#pragma once
#include <cstddef>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The top toolbar of an editor window (EPIC-82 section 7, #1404): which buttons it has, which one Ctrl+S presses,
// and why a button is off. No ImGui: panels/edt_document_toolbar.h draws it.
namespace edt
{
	// Where the link's edits go (EPIC-82 5.2): its file, an instance in its parent, or nowhere any more (the parent was
	// closed or the anchor is gone: only a new file or a discard).
	enum class toolbar_context
	{
		asset,
		instance,
		orphan,
	};

	enum class usages_state
	{
		// asset.usages has no answer yet: the button shows "..." and stays pressable.
		counting,
		ready,
		// No database (no project): the button says no number.
		unknown,
	};

	struct toolbar_usages
	{
		usages_state state = usages_state::unknown;
		std::size_t count = 0;
		// The first files that refer to the asset (at most k_confirmation_files are named).
		std::vector<std::string> first_files{};
	};

	struct toolbar_inputs
	{
		toolbar_context context = toolbar_context::asset;
		bool dirty = false;
		// The file is of an older version: Save writes the new one even without an edit (S56-6).
		bool outdated = false;
		// Why edits are locked now (Play); nullopt: not locked.
		std::optional<std::string> edits_locked{};
		// Why the link's own file cannot be written, the first of: a lower layer, a disk conflict, a project blocker.
		std::optional<std::string> source_write_blocker{};
		// Why the parent cannot take the edit (instance only).
		std::optional<std::string> parent_write_blocker{};
		// Why the edit cannot go into the asset's file now (instance only;
		// asset_open_component::save_to_asset_blocker).
		std::optional<std::string> asset_write_blocker{};
		// Why no new file can be made of the link's value (asset_open_component::save_as_new_blocker).
		std::optional<std::string> new_file_blocker{};
		// Why no new file can be made in the project (a migration runs); Save as new... only.
		std::optional<std::string> project_write_blocker{};
		toolbar_usages usages{};
		// Save to asset / Save as new... have something to run them (#1403 PR 4): without it they are not offered at
		// all. An orphan without Save as new... has Discard only, and no button Ctrl+S presses.
		bool offers_save_to_asset = true;
		bool offers_save_as_new = true;
	};

	enum class toolbar_button_id
	{
		save,
		revert,
		save_to_instance,
		save_to_asset,
		save_as_new,
		discard,
	};

	struct toolbar_button
	{
		toolbar_button_id id = toolbar_button_id::save;
		std::string label{};
		bool enabled = false;
		// Why the button is off; for one that is on, empty or what it does (Discard).
		std::string hint{};
		bool is_default = false;
	};

	struct toolbar_state
	{
		std::vector<toolbar_button> buttons{};
	};

	inline constexpr std::size_t k_confirmation_files = 5;
	// What Save to asset does that a person may not expect (the owner's wording, #1404).
	inline constexpr std::string_view k_save_to_asset_note =
		"Undo of this step puts the node back; the material file stays written.";

	toolbar_state toolbar_state_of(const toolbar_inputs& inputs);
	// The button Ctrl+S presses; null when the toolbar has none.
	const toolbar_button* default_button(const toolbar_state& state);
	const toolbar_button* find_button(const toolbar_state& state, toolbar_button_id id);
	// The pointer is into the state: a temporary one would leave it dangling.
	const toolbar_button* default_button(toolbar_state&&) = delete;
	const toolbar_button* find_button(toolbar_state&&, toolbar_button_id) = delete;

	// The question before "Save to asset" when the edit reaches other users of the file: the first
	// k_confirmation_files of `first_files` and "and M more". nullopt for one user or none: no question.
	std::optional<std::string> save_to_asset_question(std::string_view asset, std::size_t count,
		std::span<const std::string> first_files);
}
