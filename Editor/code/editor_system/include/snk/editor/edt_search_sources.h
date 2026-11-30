#pragma once
#include "edt_action_registry.h"
#include "edt_api.h"
#include "edt_panel_registry.h"
#include "edt_registration.h"
#include "edt_search_index.h"
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace desc { class desc_system; }

// The first sources of the editor's search index (#1510): what is registered with the action and the panel registries. The
// registries must outlive the registration (it is dropped before them, as every registration of the context).
namespace edt
{
	// The commands of the registry: the ones in a menu with their label as the menu shows it when the list is built, their menu and
	// shortcut; the rest an agent may call, by their summary or id (placeholders that are not tools are left out). A result's
	// `command` is the id a person may run, set only for a menu item that needs no arguments; reveal is empty (finding is not running).
	[[nodiscard]] SNK_EDITOR_API registration add_command_search_source(search_index& index, action_registry& actions);

	// The panels of the registry (open or not), under "View" when they have a View menu entry, else under "Windows"; reveal opens the panel.
	[[nodiscard]] SNK_EDITOR_API registration add_panel_search_source(search_index& index, panel_registry& panels);

	// One field of a window as the index knows it: a window registers these by hand, since ImGui keeps no list of its fields
	// (EPIC-84; later it should come from a settings schema).
	struct settings_search_entry
	{
		// The window ("Editor Settings") and its section ("Autosave"): the path of the result, outermost first.
		std::string window;
		std::string section;
		std::string label;
		// Other words and languages the field is found by.
		std::vector<std::string> keywords;
		// Goes to the field (opens its window); empty: nothing to show.
		std::function<bool()> reveal;
	};

	// The source "Settings": the fields windows have registered. Registers itself in `index` and goes with it.
	class SNK_EDITOR_API settings_search_source
	{
	public:
		explicit settings_search_source(search_index& index);
		~settings_search_source();
		settings_search_source(const settings_search_source&) = delete;
		settings_search_source& operator=(const settings_search_source&) = delete;

		// Dropping the handle takes the entries away.
		[[nodiscard]] registration add(std::vector<settings_search_entry> entries);

	private:
		struct impl;
		std::unique_ptr<impl> m_impl;
	};

	// The source "Fields": the fields of every component and desc type of the current game's schemas (not the ones hidden from the
	// editor), as "Inspector > Type > Field"; a structure field is walked into one level ("Inspector > Type > Structure > Field"), arrays
	// of structures are not walked. The revision hashes the names, keys and flags of the fields, so a hot reload that renames one shows. `descs` returns the current
	// desc system (it changes with the game layer); null: no fields. Nothing to show for them, so no reveal.
	[[nodiscard]] SNK_EDITOR_API registration add_schema_field_search_source(search_index& index, std::function<desc::desc_system*()> descs);

	// What the scene source reads of the open scene (the editor wires it to its document and hierarchy).
	struct scene_search_node
	{
		// Node ids from the world root.
		std::vector<std::uint64_t> path;
		std::string name;
		std::string world;
	};

	struct scene_search_ports
	{
		// Moves with every change of the scene document.
		std::function<std::uint64_t()> generation;
		// Visits every node of the open scene, parents before children.
		std::function<void(const std::function<void(const scene_search_node&)>&)> visit;
		// A reason (the scene cannot be searched now, e.g. Play); empty: on.
		std::function<std::string()> unavailable;
		// Selects the node; false when it is gone.
		std::function<bool(const scene_search_node&)> reveal;
	};

	[[nodiscard]] SNK_EDITOR_API registration add_scene_search_source(search_index& index, scene_search_ports ports);
}
