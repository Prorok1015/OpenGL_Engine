#include <snk/scene/scn_particles.h>
#include <snk/scene/scn_particle_system.h>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_time.h>
#include <snk/config/cfg_variables.h>

#include <entt/entt.hpp>

#include <algorithm>

namespace
{
	CFG_VAR_DEF_INT(cfg_max_alive, "particles/max_alive", static_cast<int>(scn::particles::k_default_max_alive));
}

std::size_t scn::living_particles(const entt::registry& world)
{
	std::size_t alive = 0;
	for (const auto [entity, runtime] : world.view<const particle_runtime>().each()) alive += runtime.emitter.living().size();
	return alive;
}

std::size_t scn::particle_budget(std::size_t alive)
{
	const auto most = static_cast<std::size_t>((std::max)(0, static_cast<int>(cfg_max_alive)));
	return most - (std::min)(alive, most);
}

void scn::assemble_particle_emitter(entt::registry& reg, entt::entity e, const particle_emitter_desc& desc, std::string_view)
{
	particle_emitter out;
	out.playing = desc.playing;
	out.rate = desc.rate;
	out.burst = desc.burst;
	out.duration = desc.duration;
	out.loop = desc.loop;
	out.max_particles = desc.max_particles;
	out.shape = desc.shape;
	out.extent = desc.extent;
	out.cone_angle = desc.cone_angle;
	out.speed = desc.speed;
	out.lifetime = desc.lifetime;
	out.gravity = desc.gravity;
	out.drag = desc.drag;
	out.size = desc.size;
	out.color_start = desc.color_start;
	out.color_end = desc.color_end;
	out.death_burst = desc.death_burst;
	out.death_speed = desc.death_speed;
	out.death_lifetime = desc.death_lifetime;
	out.death_size = desc.death_size;
	out.death_color_start = desc.death_color_start;
	out.death_color_end = desc.death_color_end;
	out.seed = desc.seed;
	out.prewarm = desc.prewarm;
	out.follow_node = desc.follow_node;
	out.texture = desc.texture;
	out.blend = desc.blend;
	reg.emplace_or_replace<particle_emitter>(e, out);
}

scn::particles::emitter_params scn::params_of(const particle_emitter& from)
{
	particles::emitter_params out;
	out.rate = from.rate;
	out.burst = from.burst;
	out.duration = from.duration;
	out.loop = from.loop;
	out.max_particles = from.max_particles;
	out.shape = from.shape;
	out.extent = from.extent;
	out.cone_angle = from.cone_angle;
	out.speed = { from.speed.x, from.speed.y };
	out.lifetime = { from.lifetime.x, from.lifetime.y };
	out.gravity = from.gravity;
	out.drag = from.drag;
	out.appearance = { from.size.x, from.size.y, from.color_start, from.color_end };
	out.on_death.count = from.death_burst;
	out.on_death.speed = { from.death_speed.x, from.death_speed.y };
	out.on_death.lifetime = { from.death_lifetime.x, from.death_lifetime.y };
	out.on_death.appearance = { from.death_size.x, from.death_size.y, from.death_color_start, from.death_color_end };
	out.seed = from.seed;
	out.prewarm = from.prewarm;
	return out;
}

void scn::advance_particles(entt::registry& world, std::size_t& budget)
{
	const auto gone = world.view<particle_runtime>(entt::exclude<particle_emitter>);
	world.remove<particle_runtime>(gone.begin(), gone.end());

	const auto emitters = world.view<const particle_emitter, const world_transform>();
	if (emitters.begin() == emitters.end()) return;

	const auto* time = world.ctx().find<delta_time>();
	const float seconds = time ? time->dt : 0.f;
	const auto* run = world.ctx().find<world_run_mode>();
	const bool editing = run && run->mode == ecs::run_mode::edit;
	bool moved = false;
	for (const auto [entity, emitter, transform] : emitters.each()) {
		particle_runtime& runtime = world.get_or_emplace<particle_runtime>(entity);
		const std::size_t before = runtime.emitter.living().size();
		if (editing && !runtime.preview) {
			runtime.emitter.restart();
			budget += before;
			moved = moved || before != 0;
			continue;
		}
		runtime.emitter.advance(params_of(emitter), seconds, emitter.follow_node ? glm::mat4{ 1.f } : transform.world, budget,
			emitter.playing);
		const std::size_t after = runtime.emitter.living().size();
		moved = moved || after != before || (seconds > 0.f && after != 0);
	}
	if (moved) request_redraw(world);
}
