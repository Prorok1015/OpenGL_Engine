#include <snk/scene/scn_particles.h>
#include <snk/scene/scn_particle_system.h>
#include <snk/scene/scn_particle_quads.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_spatial.h>
#include <snk/scene/level/scn_screen_anchor.h>
#include <snk/common/ds/ds_intersect.hpp>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_time.h>
#include <snk/ecs/ecs_event.hpp>
#include <snk/config/cfg_variables.h>

#include <entt/entt.hpp>

#include <algorithm>
#include <span>
#include <vector>

namespace
{
	// Whether the node or one above it moved after the transforms of this frame were computed.
	bool awaits_transform(const entt::registry& world, entt::entity node)
	{
		const auto* pending = world.ctx().find<ecs::event<scn::transform_updated>>();
		if (!pending) return false;
		for (int depth = 0; world.valid(node) && depth < 256; ++depth) {
			for (const entt::entity moved : *pending) {
				if (moved == node) return true;
			}
			const auto* parent = world.try_get<scn::parent_component>(node);
			if (!parent) break;
			node = parent->parent;
		}
		return false;
	}

	bool has_cameras_on_request(const entt::registry& world)
	{
		for (const auto [entity, view] : world.view<const scn::camera_pipeline>().each()) {
			if (view.refresh == scn::camera_refresh::on_request) return true;
		}
		return false;
	}

	// Of the cameras that keep their picture until asked, those that may see one of the boxes draw again.
	void wake_cameras(entt::registry& world, std::span<const ds::aabb3> changed)
	{
		for (auto [entity, view, camera] : world.view<scn::camera_pipeline, const scn::camera_component>().each()) {
			if (view.refresh != scn::camera_refresh::on_request) continue;
			// A camera that fills its target has its size only when drawn: a wide one stands in, which sees no less.
			const glm::ivec2 size = camera.m_viewport.size;
			const glm::ivec4 viewport = size.x > 0 && size.y > 0 ? glm::ivec4{ 0, 0, size } : glm::ivec4{ 0, 0, 4000, 1000 };
			const auto* node = world.try_get<scn::world_transform>(entity);
			const glm::mat4 from_world = node ? glm::inverse(node->world) : glm::mat4{ 1.f };
			const ds::frustum seen = ds::frustum_from(scn::camera_projection_matrix(world, entity, viewport) * from_world);
			for (const ds::aabb3& box : changed) {
				if (ds::test_frustum(seen, box) == ds::frustum_test::outside) continue;
				view.redraw = true;
				break;
			}
		}
	}

	CFG_VAR_DEF_INT(cfg_max_alive, "particles/max_alive", static_cast<int>(scn::particles::k_default_max_alive));
}

namespace
{
	void keep_orphan(entt::registry& world, entt::entity node)
	{
		auto& runtime = world.get<scn::particle_runtime>(node);
		if (runtime.last.follow_node || runtime.emitter.living().empty()) return;
		auto* orphans = world.ctx().find<scn::particle_orphans>();
		if (!orphans) orphans = &world.ctx().emplace<scn::particle_orphans>();
		orphans->list.push_back({ std::move(runtime.emitter), std::move(runtime.last), runtime.node, runtime.layers });
	}
}

void scn::keep_particles_of_removed_emitters(entt::registry& world)
{
	world.on_destroy<particle_runtime>().connect<&keep_orphan>();
}

bool scn::same_start(const particle_emitter& a, const particle_emitter& b)
{
	return a.burst == b.burst && a.prewarm == b.prewarm && a.duration == b.duration && a.loop == b.loop && a.seed == b.seed
		&& a.shape == b.shape && a.extent == b.extent && a.cone_angle == b.cone_angle;
}

void scn::restart_particles(entt::registry& world, entt::entity node)
{
	if (auto* runtime = world.try_get<particle_runtime>(node)) runtime->emitter.restart();
	if (auto* emitter = world.try_get<particle_emitter>(node)) {
		emitter->elapsed = 0.f;
		emitter->burst_fired = false;
	}
}

std::size_t scn::living_particles(const entt::registry& world)
{
	std::size_t alive = 0;
	for (const auto [entity, runtime] : world.view<const particle_runtime>().each()) alive += runtime.emitter.living().size();
	if (const auto* orphans = world.ctx().find<particle_orphans>()) {
		for (const particle_orphan& each : orphans->list) alive += each.emitter.living().size();
	}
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
	out.glow = desc.glow;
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

	const auto emitters = world.view<particle_emitter, const world_transform>();
	auto* orphans = world.ctx().find<particle_orphans>();
	if (emitters.begin() == emitters.end() && (!orphans || orphans->list.empty())) return;

	const auto* time = world.ctx().find<delta_time>();
	const float seconds = time ? time->dt : 0.f;
	const auto* run = world.ctx().find<world_run_mode>();
	const bool editing = run && run->mode == ecs::run_mode::edit;
	// Where particles were or are now, when a camera waits to be asked.
	const bool tracked = has_cameras_on_request(world);
	std::vector<ds::aabb3> changed;
	const auto note = [&](const particle_emitter& emitter, const particle_runtime& runtime, const world_transform& transform) {
		if (!tracked || runtime.emitter.living().empty()) return;
		const glm::mat4 place = emitter.follow_node ? particles::unscaled(transform.world) : glm::mat4{ 1.f };
		changed.push_back(particles::bounds_of(params_of(emitter), runtime.emitter.living(), place));
	};
	for (const auto [entity, emitter, transform] : emitters.each()) {
		particle_runtime& runtime = world.get_or_emplace<particle_runtime>(entity);
		const std::size_t before = runtime.emitter.living().size();
		const bool at_rest = editing && !runtime.preview;
		if (at_rest || world.all_of<hidden_component>(entity)) {
			note(emitter, runtime, transform);
			if (at_rest) {
				runtime.emitter.restart();
				emitter.elapsed = 0.f;
				emitter.burst_fired = false;
			}
			runtime.emitter.drop_living();
			budget += before;
			continue;
		}
		// A burst and a prewarm would stay where the node was before it got its place.
		if (!runtime.emitter.started() && !runtime.waited && awaits_transform(world, entity)) {
			runtime.waited = true;
			continue;
		}
		if (!runtime.emitter.started() && (emitter.elapsed > 0.f || emitter.burst_fired)) {
			runtime.emitter.resume(emitter.elapsed, emitter.burst_fired);
		}

		particles::emitter_params params = params_of(emitter);
		glm::mat4 place = transform.world;
		if (emitter.follow_node) {
			// The particles live in the node's space without its scale, which their shape takes and their speed does not.
			const glm::mat3 turn = particles::turn_of(transform.world);
			params.gravity = glm::transpose(turn) * params.gravity;
			place = glm::mat4{ 1.f };
			for (int axis = 0; axis < 3; ++axis) place[axis][axis] = glm::length(glm::vec3{ transform.world[axis] });
		}
		if (!runtime.emitter.started()) runtime.started_with = emitter;
		const float passed = runtime.paused && editing ? 0.f : seconds;
		if (passed > 0.f) note(emitter, runtime, transform);
		runtime.emitter.advance(params, passed, place, budget, emitter.playing);
		runtime.last = emitter;
		runtime.node = transform.world;
		const auto* layers = world.try_get<spatial_layers>(entity);
		runtime.layers = (layers ? *layers : spatial_layers{}).mask.raw();
		if (!editing) {
			emitter.elapsed = runtime.emitter.time();
			emitter.burst_fired = runtime.emitter.burst_fired();
		}
		if (passed > 0.f || runtime.emitter.living().size() != before) note(emitter, runtime, transform);
	}
	// A world in Edit has no removed emitters to see out: nor has one that Play has just left.
	if (orphans && editing) orphans->list.clear();
	if (orphans && seconds > 0.f) {
		for (particle_orphan& each : orphans->list) {
			const particles::emitter_params params = params_of(each.look);
			if (tracked) changed.push_back(particles::bounds_of(params, each.emitter.living(), glm::mat4{ 1.f }));
			each.emitter.advance(params, seconds, glm::mat4{ 1.f }, budget, false);
			if (tracked) changed.push_back(particles::bounds_of(params, each.emitter.living(), glm::mat4{ 1.f }));
		}
		std::erase_if(orphans->list, [](const particle_orphan& each) { return each.emitter.living().empty(); });
	}
	if (!changed.empty()) wake_cameras(world, changed);
}
