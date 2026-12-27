#pragma once
#include "edt_project_settings.h"

#include <snk/editor/edt_registration.h>

#include <vector>

namespace edt
{
	class action_registry;

	// project.settings.get and project.settings.set.
	[[nodiscard]] std::vector<registration> register_project_settings_commands(action_registry& actions, project_settings::ports ports);
}
