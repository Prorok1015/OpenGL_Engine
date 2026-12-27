#pragma once
#include <snk/common/snk_api.h>

#include <entt/fwd.hpp>

#include <cstddef>

namespace scn
{
	// The particles of a removed emitter go on in the world's particle_orphans from now.
	SNK_API void keep_particles_of_removed_emitters(entt::registry& world);
	SNK_API std::size_t living_particles(const entt::registry& world);
	// How many may still be born when `alive` live: the setting particles/max_alive, for all the worlds of a set together.
	SNK_API std::size_t particle_budget(std::size_t alive);
	// Once a frame, after the world's systems: every particle_emitter of the world takes the world's delta_time. In a world
	// in Edit only the emitters whose runtime has `preview` play; the others are at rest.
	SNK_API void advance_particles(entt::registry& world, std::size_t& budget);
}
