#pragma once
#include "edt_action_registry.h"
#include "edt_api.h"
#include "edt_panel_registry.h"
#include "edt_registration.h"
#include "edt_search_index.h"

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
}
