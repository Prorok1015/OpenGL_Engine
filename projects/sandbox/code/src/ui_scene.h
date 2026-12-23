#pragma once
// The logic of the sandbox's UI scene (res/levels/ui_scene.desc, #1638): what data alone cannot say. No game rules: it
// fills the cards of the grid, shows the clicked one and opens a dialog.

#include <snk/ecs/ecs_bus.hpp>
#include <snk/scene/ui/scn_ui_pointer.h>
#include <entt/fwd.hpp>

namespace sandbox
{
	inline constexpr const char* k_ui_scene_system = "sandbox::ui_scene";
	inline constexpr int k_card_art_count = 12;

	// World ctx.
	struct ui_scene_state
	{
		int selected = -1;
		entt::entity dialog{ entt::null };
		bool greeted = false;
	};

	// Register under k_ui_scene_system (post_update), after "scn::ui_grid" and before "scn::ui_layout": the elements the grid
	// makes are filled and laid out in the same frame.
	void ui_scene_system(entt::registry& reg, const ecs::event_reader<scn::ui_pointer_event>& events);
}
