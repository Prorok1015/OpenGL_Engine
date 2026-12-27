#pragma once
#include <snk/common/snk_api.h>
#include <snk/common/ds/ds_aabb3.hpp>
#include <snk/render/rnd_frame_stream.h>
#include <snk/scene/scn_particle_emitter.h>

#include <glm/glm.hpp>

#include <memory_resource>
#include <span>
#include <vector>

// What an emitter's particles give the renderer. `place` takes the space they live in to the world's.
namespace scn::particles
{
	// The box of their quads, whichever way those face; empty for none.
	SNK_API ds::aabb3 bounds_of(const emitter_params& params, std::span<const particle> living, const glm::mat4& place);
	// A quad a particle, facing the camera whose right and up these are, with its premultiplied colour.
	SNK_API void build_quads(const emitter_params& params, std::span<const particle> living, const glm::mat4& place,
		const glm::vec3& right, const glm::vec3& up, std::pmr::vector<rnd::stream_quad>& out);
}
