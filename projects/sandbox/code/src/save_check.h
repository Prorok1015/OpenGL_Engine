#pragma once
// The save level of code (res/levels/save_check.desc, #2281): a number in a slot of gs::saves, one more with each Space.
// What it loads and whether a save was kept goes to the log, where the check of the browser build reads it.

#include <snk/ecs/ecs_system.h>

namespace gs { class saves; }

namespace sandbox
{
	inline constexpr const char* k_save_check_system = "sandbox::save_check";

	// `saves` outlives the systems of the module.
	void register_save_check_system(ecs::system_factory& systems, gs::saves& saves);
}
