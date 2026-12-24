#pragma once
// The debug draw level (res/levels/debug_draw.desc, #566): what a game shows of itself while it is made. No entity stands for
// the walker: all that is on the screen is drawn by scn::debug_draw.

#include <snk/ecs/ecs_system.h>
#include <entt/entity/fwd.hpp>

namespace sandbox
{
	inline constexpr const char* k_field_debug_system = "sandbox::field_debug";

	// The field's grid, a walker on its round, where it goes and the cell it is in.
	void field_debug_system(const entt::registry& world);

	void register_field_debug_system(ecs::system_factory& systems);
}
