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
	// Every command of the registry: the ones in a menu with their label, menu and shortcut, the rest by their summary or id.
	// A result's `command` is the id a person may run; reveal is empty (finding is not running).
	[[nodiscard]] SNK_EDITOR_API registration add_command_search_source(search_index& index, action_registry& actions);

	// The panels of the registry (open or not); reveal opens the panel.
	[[nodiscard]] SNK_EDITOR_API registration add_panel_search_source(search_index& index, panel_registry& panels);
}
