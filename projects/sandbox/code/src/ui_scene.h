#pragma once
// The logic of the sandbox's UI levels (res/levels/ui_scene.desc and ui_room.desc, #1638): what data alone cannot say. No game rules: it
// fills the cards of the grid, shows the clicked one and opens a dialog.

#include <snk/ecs/ecs_bus.hpp>
#include <snk/ecs/ecs_channel.hpp>
#include <snk/scene/ui/scn_ui_pointer.h>
#include <snk/ecs/ecs_system.h>
#include <entt/entity/fwd.hpp>
#include <glm/vec4.hpp>

#include <cstdint>

#include <unordered_map>
#include <utility>

namespace sandbox
{
	inline constexpr const char* k_ui_scene_system = "sandbox::ui_scene";
	inline constexpr int k_card_art_count = 12;
	// The frame of the card shown beside the grid: a colour of its own, not a state, so a dialog over it keeps it.
	inline constexpr glm::vec4 k_selected_card_color{ 0.36f, 0.42f, 0.7f, 1.f };

	// World ctx, lost when the world is made again (a module reload in Play): only what can be found or filled anew.
	struct ui_scene_state
	{
		int selected = -1;
		// The item each card was last filled with. Not a component: a reload refuses a world with one it cannot save.
		std::unordered_map<entt::entity, int> shown;
	};

	// The dialog the scene has open, entt::null when none: found in the world, which a reload keeps.
	entt::entity open_dialog_of(const entt::registry& reg);

	// Register under k_ui_scene_system (post_update), after "scn::ui_grid" and before "scn::ui_layout": the elements the grid
	// makes are filled and laid out in the same frame.
	void ui_scene_system(entt::registry& reg, const ecs::event_reader<scn::ui_pointer_event>& events);

	// The room (res/levels/ui_room.desc): a HUD over a monitor in a 3D scene, two worlds of one set. The HUD says which
	// card is chosen on the blackboard; a press of the monitor's slot puts that card there, as does a card dragged onto it.
	inline constexpr const char* k_ui_room_hud_system = "sandbox::ui_room_hud";
	inline constexpr const char* k_ui_room_monitor_system = "sandbox::ui_room_monitor";
	inline constexpr ecs::bb_key<int> k_selected_card_key{ "sandbox.selected_card" };
	inline constexpr int k_monitor_hand_count = 3;

	void ui_room_hud_system(entt::registry& reg, const ecs::event_reader<scn::ui_pointer_event>& events);
	void ui_room_monitor_system(entt::registry& reg, const ecs::event_reader<scn::ui_pointer_event>& events);

	// The skill tree (res/levels/ui_skills.desc, #2261): a node named "from>to" is the line between those two skills of the
	// same scroll area. A click of a skill brings it to the middle.
	inline constexpr const char* k_skill_tree_system = "sandbox::skill_tree";

	// World ctx: the layout the lines were last joined for.
	struct skill_tree_state
	{
		std::uint64_t layout = 0;
		// Of each line: the skills it joins, looked up by name once.
		std::unordered_map<entt::entity, std::pair<entt::entity, entt::entity>> ends;
	};

	// Register under k_skill_tree_system (post_update), after "scn::ui_layout": it reads the rects of the frame.
	void skill_tree_system(entt::registry& reg, const ecs::event_reader<scn::ui_pointer_event>& events);

	void register_ui_systems(ecs::system_factory& factory);
}
