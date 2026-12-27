#include "edt_particle_preview.h"
#include <snk/common/mem_allocator.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_particles.h>

#include <entt/entt.hpp>

#include <algorithm>
#include <vector>

void edt::preview_particles(entt::registry& world, entt::entity selected)
{
	std::pmr::vector<entt::entity> below(ds::frame_allocator());
	if (selected != entt::null && world.valid(selected)) {
		below.push_back(selected);
		for (std::size_t i = 0; i < below.size(); ++i) {
			const auto* children = world.try_get<scn::children_component>(below[i]);
			if (!children) continue;
			for (const entt::entity child : children->children) {
				// A list of children that is no tree does not walk forever.
				if (world.valid(child) && std::ranges::find(below, child) == below.end()) below.push_back(child);
			}
		}
	}
	for (const auto [entity, emitter] : world.view<const scn::particle_emitter>().each()) {
		if (std::ranges::find(below, entity) == below.end()) {
			if (auto* runtime = world.try_get<scn::particle_runtime>(entity)) {
				runtime->preview = false;
				runtime->paused = false;
			}
			continue;
		}
		scn::particle_runtime& runtime = world.get_or_emplace<scn::particle_runtime>(entity);
		runtime.preview = true;
		if (runtime.emitter.started() && !scn::same_start(runtime.started_with, emitter)) scn::restart_particles(world, entity);
	}
}
