#pragma once
#include <snk/game_cook/gck_cook.h>

namespace gck
{
	// cook_request::allow_outdated: the cook of a migrated copy of the project (EPIC-71 section 6.1).
	cook_report cook_migrated_copy(const cook_request& request, const cook_context& context);
}
