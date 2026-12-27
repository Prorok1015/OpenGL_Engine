#pragma once
#include "edt_project_settings.h"

#include <snk/editor/edt_registration.h>

#include <vector>

namespace edt
{
	class action_registry;

	// project.lighting.get and project.lighting.set. No "settings" in the names: an agent command so named may not write.
	[[nodiscard]] std::vector<registration> register_project_settings_commands(action_registry& actions, project_settings::ports ports);
}
