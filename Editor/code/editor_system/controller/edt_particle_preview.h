#pragma once
#include <entt/fwd.hpp>

namespace edt
{
	// The particle emitters of `selected` and of the nodes below it play in the world, every other one rests; entt::null:
	// all rest. A change to a field that only the start of an emission shows begins it again. Call every frame: a rebuild
	// of the world drops the switches.
	void preview_particles(entt::registry& world, entt::entity selected);
}
