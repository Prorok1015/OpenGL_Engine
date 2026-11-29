#include <snk/scene/scn_timeline_player.h>
#include <snk/common/ds/ds_task_system.hpp>
#include <snk/common/engine_assert.h>
#include <snk/common/logger/engine_log.h>
#include <snk/ecs/ecs_bus.hpp>
#include <snk/ecs/ecs_event.hpp>
#include <snk/ecs/ecs_system.h>
#include <snk/resource/res_system.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/scn_animated_trs.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_time.h>
#include <snk/scene/scn_timeline_binding.h>
#include <algorithm>
#include <functional>
#include <cmath>
#include <limits>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <boost/json.hpp>
#include <entt/entity/registry.hpp>

struct scn::timeline_player_runtime
{
	res::tag loaded_clip{};
	bool requested = false;
	res::res_handle<timeline_desc> handle{};
	std::shared_ptr<bound_timeline> bound{};
	// The next step counts its start as crossed: the first frame after play_timeline (EPIC-83 section 9.3).
	bool fresh = false;
	// play_timeline with a negative speed: a clip "once" starts at its end once its duration is known.
	bool start_at_end = false;
	// Edit: the tracks were written for the editor's preview, the values before them are kept (keep_originals).
	bool previewing = false;
	// The binding wrote its tracks and still does: false again once they are released.
	bool writing = false;
	// seek_timeline on a player that does not move: the pose at that time is written once, without events.
	bool scrub = false;
	// A preview that stopped and was scrubbed since: it keeps its pose until the preview ends.
	bool scrubbed = false;
	bool warned_passes = false;
	std::string load_error{};
	std::size_t errors_seen = 0;
	std::size_t errors_fingerprint = 0;
	// The problems generation of the layer the player plays in (timeline_services::problems_generation).
	std::uint64_t* problems_generation = nullptr;

	timeline_player_runtime() = default;
	timeline_player_runtime(const timeline_player_runtime&) = delete;
	timeline_player_runtime& operator=(const timeline_player_runtime&) = delete;
	~timeline_player_runtime()
	{
		if ((!load_error.empty() || errors_seen > 0) && problems_generation) {
			++*problems_generation;
		}
	}
};

namespace
{
	void problems_changed(scn::timeline_player_runtime& runtime)
	{
		if (runtime.problems_generation) {
			++*runtime.problems_generation;
		}
	}

	// Engine-only state of a world's players, in its ctx.
	struct timeline_world
	{
		scn::timeline_services services{};
		bool warned_without_services = false;
		std::vector<entt::entity> order{};
		std::uint64_t order_spawn = std::numeric_limits<std::uint64_t>::max();
		// Every player whose binding may have written a node, with the state that binding lives in: when the component goes
		// (removed, its entity destroyed, replaced by another value) the world still has it to put back what a preview kept
		// and take animated_trs off. Held here, in the world's ctx, so it goes with the world as the binding must.
		std::unordered_map<entt::entity, std::shared_ptr<scn::timeline_player_runtime>> bound{};
	};

	bool still_animates(const entt::registry& reg, const timeline_world& world, entt::entity released, entt::entity node)
	{
		for (const auto& [other, runtime] : world.bound) {
			if (other == released || !runtime || !runtime->bound || !runtime->writing) {
				continue;
			}
			const auto* player = reg.try_get<scn::timeline_player>(other);
			if (!player || player->runtime != runtime) {
				continue;
			}
			const std::vector<entt::entity> targets = scn::animated_trs_targets(*runtime->bound);
			if (std::ranges::find(targets, node) != targets.end()) {
				return true;
			}
		}
		return false;
	}

	// Ends what the binding wrote: a preview's kept values go back (EPIC-83 section 9.1: a preview never changes the level),
	// then animated_trs comes off the nodes its transform tracks wrote, except a node another player still writes: its
	// channels are written again every frame, so that player keeps the node out of a save on its own.
	void release_targets(entt::registry& reg, const timeline_world& world, entt::entity player, scn::timeline_player_runtime& runtime)
	{
		const bool was_writing = runtime.writing;
		runtime.writing = false;
		runtime.scrubbed = false;
		if (!runtime.bound) {
			runtime.previewing = false;
			return;
		}
		if (runtime.previewing) {
			scn::restore_originals(*runtime.bound, reg);
			scn::keep_originals(*runtime.bound, false);
		}
		runtime.previewing = false;
		if (!was_writing) {
			return;
		}
		for (const entt::entity node : scn::animated_trs_targets(*runtime.bound)) {
			if (reg.valid(node) && reg.all_of<scn::animated_trs>(node) && !still_animates(reg, world, player, node)) {
				reg.remove<scn::animated_trs>(node);
			}
		}
	}

	void forget_player(entt::registry& reg, timeline_world& world, entt::entity entity)
	{
		const auto it = world.bound.find(entity);
		if (it == world.bound.end()) {
			return;
		}
		const std::shared_ptr<scn::timeline_player_runtime> runtime = std::move(it->second);
		world.bound.erase(it);
		if (runtime) {
			release_targets(reg, world, entity, *runtime);
		}
	}

	void on_player_destroyed(entt::registry& reg, entt::entity entity)
	{
		if (auto* world = reg.ctx().find<timeline_world>()) {
			forget_player(reg, *world, entity);
		}
	}

	// A replace (a catalog read, the Inspector) puts another value there: the binding of the old one is gone with it.
	void on_player_replaced(entt::registry& reg, entt::entity entity)
	{
		auto* world = reg.ctx().find<timeline_world>();
		if (!world) {
			return;
		}
		const auto it = world->bound.find(entity);
		if (it != world->bound.end() && reg.get<scn::timeline_player>(entity).runtime != it->second) {
			forget_player(reg, *world, entity);
		}
	}

	bool main_thread()
	{
		return !ds::task_system::on_worker();
	}

	scn::timeline_player_runtime& runtime_of(scn::timeline_player& player)
	{
		if (!player.runtime) {
			player.runtime = std::make_shared<scn::timeline_player_runtime>();
			// A player that comes playing from its time 0 (a level's, a copy made before it moved) starts there.
			player.runtime->fresh = player.playing && player.time == 0.0;
		}
		return *player.runtime;
	}

	void set_load_error(scn::timeline_player_runtime& runtime, std::string error)
	{
		if (runtime.load_error != error) {
			runtime.load_error = std::move(error);
			problems_changed(runtime);
		}
	}

	// What the binding reports, as one number: another set of errors of the same size is a change too.
	std::size_t fingerprint_of(std::span<const scn::timeline_bind_error> errors)
	{
		std::size_t seed = errors.size();
		const auto mix = [&seed](std::size_t value) { seed ^= value + 0x9e3779b97f4a7c15ull + (seed << 6) + (seed >> 2); };
		for (const scn::timeline_bind_error& error : errors) {
			mix(error.track);
			mix(std::hash<std::string>{}(error.pointer));
			mix(std::hash<std::string>{}(error.reason));
		}
		return seed;
	}

	bool path_less(const entt::registry& reg, entt::entity a, entt::entity b)
	{
		const auto* pa = reg.try_get<scn::node_id_component>(a);
		const auto* pb = reg.try_get<scn::node_id_component>(b);
		if (pa && pb && pa->path != pb->path) {
			return pa->path < pb->path;
		}
		if ((pa != nullptr) != (pb != nullptr)) {
			return pa != nullptr;
		}
		return entt::to_integral(a) < entt::to_integral(b);
	}

	// Sorted again only when a node got a path or the set of players changed: a frame without either compares integers.
	void refresh_order(entt::registry& reg, timeline_world& world)
	{
		const auto& pool = reg.storage<scn::timeline_player>();
		const auto* index = reg.ctx().find<scn::node_index>();
		const std::uint64_t spawn = index ? index->spawn_generation() : 0;
		bool same = world.order.size() == pool.size() && world.order_spawn == spawn;
		for (std::size_t i = 0; same && i < world.order.size(); ++i) {
			same = pool.contains(world.order[i]);
		}
		if (same) {
			return;
		}
		auto players = reg.view<scn::timeline_player>();
		world.order.assign(players.begin(), players.end());
		std::ranges::sort(world.order, [&reg](entt::entity a, entt::entity b) { return path_less(reg, a, b); });
		world.order_spawn = spawn;
	}

	void advance(entt::registry& reg, timeline_world& world, entt::entity entity, scn::timeline_player& player,
		const scn::timeline_frame& frame, scn::timeline_frame_output& out)
	{
		// A value put there without a replace signal (an assignment through get<>): its old binding is gone all the same.
		if (const auto it = world.bound.find(entity); it != world.bound.end() && it->second != player.runtime) {
			forget_player(reg, world, entity);
		}
		const scn::timeline_services& services = world.services;
		const bool moving = player.playing && !player.paused;
		const bool scrub = player.runtime && player.runtime->scrub;
		if (frame.editing) {
			// Edit (EPIC-83 section 9.1): only a preview writes, while it plays, is paused or was scrubbed. Anything else that
			// wrote (a preview that ended, a player that played before the world went back to Edit) is released.
			const bool held = player.preview && (player.playing || scrub || (player.runtime && player.runtime->scrubbed));
			if (!held) {
				if (player.runtime && (player.runtime->writing || player.runtime->previewing)) {
					release_targets(reg, world, entity, *player.runtime);
				}
				return;
			}
		}
		if (!moving && !scrub) {
			return;
		}
		scn::timeline_player_runtime& runtime = runtime_of(player);
		runtime.problems_generation = services.problems_generation;
		if (!runtime.requested || !(runtime.loaded_clip == player.clip)) {
			if (runtime.requested) {
				release_targets(reg, world, entity, runtime);
				problems_changed(runtime);
			}
			runtime.loaded_clip = player.clip;
			runtime.requested = true;
			runtime.bound.reset();
			runtime.errors_seen = 0;
			runtime.errors_fingerprint = 0;
			runtime.handle = res::res_handle<scn::timeline_desc>{};
			if (!player.clip.is_valid()) {
				set_load_error(runtime, "the player has no clip");
				return;
			}
			runtime.handle = services.resources->require<scn::timeline_desc>(player.clip);
		}
		if (!player.clip.is_valid()) {
			return;
		}
		const std::shared_ptr<scn::timeline_desc> timeline = runtime.handle.get();
		if (!timeline) {
			if (runtime.handle.has_error()) {
				set_load_error(runtime, runtime.handle.error_text());
			}
			return;
		}
		set_load_error(runtime, {});

		bool finished = false;
		if (moving) {
			const double duration = timeline->duration;
			if (runtime.start_at_end) {
				runtime.start_at_end = false;
				if (timeline->wrap == scn::timeline_wrap::once) {
					player.time = duration;
				}
			}
			const float dt = player.unscaled ? frame.unscaled_dt : frame.dt;
			const double from = player.time;
			double to = from + static_cast<double>(dt) * static_cast<double>(player.speed);
			if (timeline->wrap == scn::timeline_wrap::once) {
				if (player.speed >= 0.0f && to >= duration) {
					to = duration;
					finished = true;
				} else if (player.speed < 0.0f && to <= 0.0) {
					to = 0.0;
					finished = true;
				}
			}
			if (to != from) {
				// In Pause the bus delivers nothing until Play: what an unscaled player crosses there is dropped, as on a seek.
				if (!frame.editing && !frame.paused && !timeline->events.empty()) {
					const scn::timeline_crossings crossings = scn::crossed_markers(*timeline, from, to, runtime.fresh);
					if (crossings.skipped_passes > 0 && !runtime.warned_passes) {
						runtime.warned_passes = true;
						egLOG_WARN("timeline", "'{}': a frame went over more than {} runs of the clip, the events of {} more were dropped",
							player.clip.view(), scn::k_timeline_max_passes, crossings.skipped_passes);
					}
					for (const scn::timeline_crossing& crossing : crossings.crossed) {
						const scn::timeline_marker& marker = timeline->events[crossing.marker];
						out.events.push_back({ entity, player.clip, marker.name, marker.data.value });
					}
				}
				runtime.fresh = false;
			}
			player.time = to;
			runtime.scrubbed = false;
		}

		scn::timeline_bind_context ctx;
		ctx.registry = &reg;
		ctx.root = entity;
		ctx.timeline = timeline;
		ctx.catalog = services.catalog;
		ctx.resources = services.resources;
		ctx.descs = services.descs;
		// A world lives in one layer from its creation to its end: its catalog's version() covers what a module adds.
		ctx.layer_generation = 0;
		if (!runtime.bound) {
			runtime.bound = scn::bind_timeline(ctx);
			world.bound[entity] = player.runtime;
		}
		if (frame.editing && !runtime.previewing) {
			scn::keep_originals(*runtime.bound, true);
			runtime.previewing = true;
		}
		runtime.writing = true;
		scn::apply_timeline(*runtime.bound, ctx, static_cast<float>(scn::timeline_local_time(timeline->wrap, timeline->duration, player.time)));
		const std::span<const scn::timeline_bind_error> errors = scn::bind_errors(*runtime.bound);
		if (const std::size_t fingerprint = fingerprint_of(errors); fingerprint != runtime.errors_fingerprint || errors.size() != runtime.errors_seen) {
			runtime.errors_seen = errors.size();
			runtime.errors_fingerprint = fingerprint;
			problems_changed(runtime);
		}
		if (scrub) {
			runtime.scrub = false;
			runtime.scrubbed = !moving;
		}
		if (finished) {
			player.playing = false;
			if (!frame.editing && !frame.paused) {
				out.finished.push_back({ entity, player.clip });
			}
		}
	}

	struct marker_instance
	{
		double at = 0.0;
		std::int64_t pass = 0;
		std::size_t marker = 0;
	};

	bool odd(std::int64_t pass)
	{
		return (pass % 2) != 0;
	}

	void timeline_system(entt::registry& reg, const scn::delta_time& dt, const scn::unscaled_delta_time& unscaled,
		const scn::world_run_mode& mode, ecs::event_writer<scn::timeline_event>& events,
		ecs::event_writer<scn::timeline_finished>& finished)
	{
		scn::timeline_frame frame;
		frame.dt = dt.dt;
		frame.unscaled_dt = unscaled.dt;
		frame.editing = mode.mode == ecs::run_mode::edit;
		frame.paused = mode.mode == ecs::run_mode::pause;
		scn::timeline_frame_output out;
		scn::update_timeline_players(reg, frame, out);
		// A set whose bus does not carry the types (a standalone test set) has nobody to tell.
		if (events.bound()) {
			for (auto& event : out.events) {
				events.emit(std::move(event));
			}
		}
		if (finished.bound()) {
			for (auto& event : out.finished) {
				finished.emit(std::move(event));
			}
		}
	}

	void timeline_trs_system(entt::registry& reg, ecs::event<scn::transform_updated>& updated)
	{
		scn::finish_transforms(reg, updated);
	}

	boost::json::object event_json(entt::entity entity, const res::tag& clip)
	{
		boost::json::object out;
		if (entity == entt::null) {
			out["entity"] = nullptr;
		} else {
			out["entity"] = entt::to_integral(entity);
		}
		out["clip"] = clip.view();
		return out;
	}
}

std::string scn::timeline_event_json(const timeline_event& event)
{
	boost::json::object out = event_json(event.entity, event.clip);
	out["name"] = event.name;
	out["data"] = event.data;
	return boost::json::serialize(out);
}

std::string scn::timeline_finished_json(const timeline_finished& event)
{
	return boost::json::serialize(event_json(event.entity, event.clip));
}

void scn::attach_timeline_services(entt::registry& world, const timeline_services& services)
{
	world.ctx().emplace<timeline_world>().services = services;
	world.on_destroy<timeline_player>().disconnect<&on_player_destroyed>();
	world.on_destroy<timeline_player>().connect<&on_player_destroyed>();
	world.on_update<timeline_player>().disconnect<&on_player_replaced>();
	world.on_update<timeline_player>().connect<&on_player_replaced>();
}

double scn::timeline_local_time(timeline_wrap wrap, float duration, double time)
{
	const double length = duration;
	if (!(length > 0.0) || !std::isfinite(time)) {
		return 0.0;
	}
	switch (wrap) {
	case timeline_wrap::once:
		return std::clamp(time, 0.0, length);
	case timeline_wrap::loop:
		return time - std::floor(time / length) * length;
	case timeline_wrap::ping_pong: {
		const double pass = std::floor(time / length);
		const double into = time - pass * length;
		return odd(static_cast<std::int64_t>(pass)) ? length - into : into;
	}
	}
	return 0.0;
}

scn::timeline_crossings scn::crossed_markers(const timeline_desc& timeline, double from, double to, bool from_included)
{
	timeline_crossings out;
	const double length = timeline.duration;
	if (!(length > 0.0) || timeline.events.empty() || !std::isfinite(from) || !std::isfinite(to)) {
		return out;
	}
	if (timeline.wrap == timeline_wrap::once) {
		from = std::clamp(from, 0.0, length);
		to = std::clamp(to, 0.0, length);
	}
	if (from == to && !from_included) {
		return out;
	}
	const bool forward = to >= from;
	// The cap counts the distance played, in whole runs: 0.9 -> 4.1 of a 1 s loop is 3.2 runs, under the cap, though it
	// touches five of them. What lies past the cap is dropped, counted in whole runs.
	const double reach = static_cast<double>(k_timeline_max_passes) * length;
	if (std::abs(to - from) > reach) {
		out.skipped_passes = static_cast<std::size_t>(std::ceil((std::abs(to - from) - reach) / length));
		to = forward ? from + reach : from - reach;
	}
	const double low = std::min(from, to);
	const double high = std::max(from, to);
	std::int64_t first_pass = static_cast<std::int64_t>(std::floor(low / length));
	std::int64_t last_pass = static_cast<std::int64_t>(std::floor(high / length));
	if (timeline.wrap == timeline_wrap::once) {
		first_pass = 0;
		last_pass = 0;
	}
	const std::size_t taken = static_cast<std::size_t>(last_pass - first_pass) + 1;

	const auto crossed = [&](double at) {
		if (from_included && at == from) {
			return true;
		}
		return forward ? (at > from && at <= to) : (at < from && at >= to);
	};
	std::vector<marker_instance> instances;
	for (std::size_t step = 0; step < taken; ++step) {
		const std::int64_t pass = forward ? first_pass + static_cast<std::int64_t>(step) : last_pass - static_cast<std::int64_t>(step);
		const std::size_t begin = instances.size();
		for (std::size_t i = 0; i < timeline.events.size(); ++i) {
			const timeline_marker& marker = timeline.events[i];
			if (marker.invalid) {
				continue;
			}
			const double local = marker.time;
			const bool mirrored = timeline.wrap == timeline_wrap::ping_pong && odd(pass);
			const double at = static_cast<double>(pass) * length + (mirrored ? length - local : local);
			if (crossed(at)) {
				instances.push_back({ at, pass, i });
			}
		}
		std::sort(instances.begin() + static_cast<std::ptrdiff_t>(begin), instances.end(),
			[forward](const marker_instance& a, const marker_instance& b) {
				if (a.at != b.at) {
					return forward ? a.at < b.at : a.at > b.at;
				}
				return a.marker < b.marker;
			});
	}
	out.crossed.reserve(instances.size());
	// The turn of a ping_pong is the end of one run and the start of the next: each marker there fires once. Instances at
	// one time follow each other (the passes go in order, each sorted), whatever the number of markers there.
	std::vector<std::size_t> at_this_time;
	for (std::size_t i = 0; i < instances.size(); ++i) {
		if (i == 0 || instances[i].at != instances[i - 1].at) {
			at_this_time.clear();
		}
		if (std::ranges::find(at_this_time, instances[i].marker) != at_this_time.end()) {
			continue;
		}
		at_this_time.push_back(instances[i].marker);
		out.crossed.push_back({ instances[i].pass, instances[i].marker });
	}
	return out;
}

bool scn::play_timeline(entt::registry& reg, entt::entity entity, const res::tag& clip, float speed)
{
	ASSERT_MSG(main_thread(), "play_timeline: main thread only");
	if (!reg.valid(entity) || !clip.is_valid() || !std::isfinite(speed)) {
		egLOG_WARN("timeline", "play_timeline '{}': no such entity, no clip or a speed that is no number", clip.view());
		return false;
	}
	timeline_player& player = reg.get_or_emplace<timeline_player>(entity);
	if (player.playing && player.clip == clip) {
		player.speed = speed;
		player.paused = false;
		return true;
	}
	player.clip = clip;
	player.speed = speed;
	player.time = 0.0;
	player.playing = true;
	player.paused = false;
	timeline_player_runtime& runtime = runtime_of(player);
	runtime.fresh = true;
	runtime.scrub = false;
	runtime.start_at_end = speed < 0.0f;
	return true;
}

bool scn::stop_timeline(entt::registry& reg, entt::entity entity)
{
	ASSERT_MSG(main_thread(), "stop_timeline: main thread only");
	auto* player = reg.valid(entity) ? reg.try_get<timeline_player>(entity) : nullptr;
	if (!player) {
		return false;
	}
	player->playing = false;
	player->paused = false;
	if (player->runtime) {
		player->runtime->scrub = false;
		player->runtime->scrubbed = false;
	}
	return true;
}

bool scn::pause_timeline(entt::registry& reg, entt::entity entity)
{
	ASSERT_MSG(main_thread(), "pause_timeline: main thread only");
	auto* player = reg.valid(entity) ? reg.try_get<timeline_player>(entity) : nullptr;
	if (!player || !player->playing) {
		return false;
	}
	player->paused = true;
	return true;
}

bool scn::resume_timeline(entt::registry& reg, entt::entity entity)
{
	ASSERT_MSG(main_thread(), "resume_timeline: main thread only");
	auto* player = reg.valid(entity) ? reg.try_get<timeline_player>(entity) : nullptr;
	if (!player || !player->clip.is_valid()) {
		return false;
	}
	player->playing = true;
	player->paused = false;
	// A play backwards not yet started still starts at the end on its first frame.
	runtime_of(*player).fresh = false;
	return true;
}

bool scn::seek_timeline(entt::registry& reg, entt::entity entity, double time)
{
	ASSERT_MSG(main_thread(), "seek_timeline: main thread only");
	auto* player = reg.valid(entity) ? reg.try_get<timeline_player>(entity) : nullptr;
	if (!player || !std::isfinite(time)) {
		return false;
	}
	player->time = time;
	timeline_player_runtime& runtime = runtime_of(*player);
	runtime.fresh = false;
	runtime.start_at_end = false;
	// A player that does not move shows the pose of that time on the next frame (a scrub).
	runtime.scrub = !player->playing || player->paused;
	return true;
}

bool scn::set_timeline_speed(entt::registry& reg, entt::entity entity, float speed)
{
	ASSERT_MSG(main_thread(), "set_timeline_speed: main thread only");
	auto* player = reg.valid(entity) ? reg.try_get<timeline_player>(entity) : nullptr;
	if (!player || !std::isfinite(speed)) {
		return false;
	}
	player->speed = speed;
	return true;
}

void scn::update_timeline_players(entt::registry& reg, const timeline_frame& frame, timeline_frame_output& out)
{
	const auto* pool = std::as_const(reg).storage<timeline_player>();
	if (!pool || pool->empty()) {
		return;
	}
	auto* world = reg.ctx().find<timeline_world>();
	if (!world || !world->services.resources || !world->services.catalog) {
		if (!world) {
			world = &reg.ctx().emplace<timeline_world>();
		}
		if (!world->warned_without_services) {
			world->warned_without_services = true;
			egLOG_WARN("timeline", "a world with timeline players has no layer to bind them in: nothing plays");
		}
		return;
	}
	refresh_order(reg, *world);
	for (const entt::entity entity : world->order) {
		if (auto* player = reg.try_get<timeline_player>(entity)) {
			advance(reg, *world, entity, *player, frame, out);
		}
	}
}

std::vector<scn::timeline_player_problem> scn::timeline_player_problems(const entt::registry& reg)
{
	std::vector<timeline_player_problem> out;
	const auto* pool = reg.storage<timeline_player>();
	if (!pool) {
		return out;
	}
	for (auto [entity, player] : pool->each()) {
		if (!player.runtime) {
			continue;
		}
		const timeline_player_runtime& runtime = *player.runtime;
		if (!runtime.load_error.empty()) {
			out.push_back({ entity, player.clip, {}, runtime.load_error });
		}
		if (runtime.bound) {
			for (const timeline_bind_error& error : bind_errors(*runtime.bound)) {
				out.push_back({ entity, player.clip, error.pointer, error.reason });
			}
		}
	}
	return out;
}


void scn::init_timeline_system(ecs::system_factory& factory)
{
	// Runs in Edit too, for the editor's preview: only a player with `preview` moves there.
	factory.register_system<timeline_system>("scn::timeline", { .phase = ecs::phase::update, .run_in_edit = true });
	// Right after the players, so the transform phase of the same frame sees the new local_transform.
	factory.register_system<timeline_trs_system>("scn::timeline_trs",
		{ .phase = ecs::phase::update, .after = { "scn::timeline" }, .run_in_edit = true });
}
