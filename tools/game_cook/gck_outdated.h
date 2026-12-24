#pragma once
#include <snk/game_cook/gck_cook.h>

namespace prj { struct project_context; }

namespace gck
{
	// Why `path` may not be written because the game modules of `project` load from there, or empty.
	std::string built_modules_problem(const std::filesystem::path& path, const prj::project_context& project);
	// cook_request::allow_outdated: the cook of a migrated copy of the project (EPIC-71 section 6.1).
	cook_report cook_migrated_copy(const cook_request& request, const cook_context& context);
}
