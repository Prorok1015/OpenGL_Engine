#pragma once
// The sandbox's level of two languages (res/levels/ui_language.desc, EPIC-76): a count whose plural form follows the
// language, and a button that changes the language.

#include <snk/ecs/ecs_system.h>

namespace gs
{
	class module_context;
}

namespace sandbox
{
	inline constexpr const char* k_ui_language_system = "sandbox::ui_language";

	// Register under k_ui_language_system (post_update), before "scn::localize_text": the count it sets is shown in the
	// same frame.
	void register_ui_language_system(ecs::system_factory& factory, gs::module_context& context);
}
