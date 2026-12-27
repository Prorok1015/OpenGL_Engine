#pragma once
#include <snk/common/snk_api.h>

#include <entt/fwd.hpp>

namespace scn
{
	// Once a frame, after the world's systems: every particle_emitter of the world takes the world's delta_time.
	SNK_API void advance_particles(entt::registry& world);
}
