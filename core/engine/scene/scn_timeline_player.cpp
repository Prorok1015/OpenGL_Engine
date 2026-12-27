#include <snk/scene/scn_timeline_player.h>
#include <snk/scene/scn_animation.h>
#include <snk/scene/scn_animation_collection_desc.h>
#include <snk/common/ds/ds_task_system.hpp>
#include <snk/common/deprecated_use.h>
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
#include <snk/scene/scn_tween.h>
#include "scn_timeline_binding_detail.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>
#include <boost/json.hpp>
#include <entt/entity/registry.hpp>

struct scn::timeline_player_runtime
{
	// The clip a transition leaves (play_timeline with a blend, EPIC-83 section 9.4): it goes on at its own time and speed
	// under the new one, sends no event, and is let go when the blend is over.
	struct outgoing_clip
	{
		res::tag clip{};
		res::res_handle<timeline_desc> handle{};
		std::shared_ptr<bound_timeline> bound{};
		double time = 0.0;
		float speed = 1.0f;
		bool previewing = false;
		timeline_player_wrap wrap = timeline_player_wrap::as_clip;
	};

	// A tween (scn_tween.h): its one-track timeline, made in memory, and its binding.
	struct tween_state
	{
		std::uint64_t id = 0;
		std::string component{};
		std::string path{};
		std::shared_ptr<timeline_desc> timeline{};
		std::shared_ptr<bound_timeline> bound{};
		double time = 0.0;
		// When it started, against the clip's start (`clip_started`): the later one writes later.
		std::uint64_t started = 0;
		// The start value is the material's, which was still loading: taken once it is there.
		bool start_waits = false;
		// It wrote its last value: it goes on the next frame, once the transform phase built that pose.
		bool done = false;
		// What its binding warns about (fingerprint_of; 0: nothing), shown in Problems while it lives (#1537).
		std::size_t errors_fingerprint = 0;
	};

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
	// play_timeline with a blend asks for a clip; until it is loaded the clip that plays goes on as it was.
	struct pending_clip
	{
		res::tag clip{};
		float speed = 1.0f;
		float blend = 0.0f;
		res::res_handle<timeline_desc> handle{};
		bool requested = false;
		// When it was asked for, against the tweens' starts.
		std::uint64_t started = 0;
		// seek_timeline called meanwhile: the new clip starts there.
		std::optional<double> seek{};
		// The player's wrap from the frame the clip is handed over (none: it stays).
		std::optional<scn::timeline_player_wrap> wrap{};
	};

	// A blend whose clip did not load: the transition was given up (the Problems source "anim").
	struct transition_problem
	{
		res::tag clip{};
		std::string reason{};
	};

	std::optional<pending_clip> pending{};
	// The clip reached its end by itself (`playing` went false there), not by stop_timeline or a hand on `playing`: a
	// transition and a blend still loading go on.
	bool ended = false;
	std::optional<transition_problem> transition_error{};
	// The transition the clip that plays is in, with the clip it leaves (none: it interrupted another transition or came
	// after a clip that had ended, and blends from the values the fields held).
	bool blending = false;
	std::optional<outgoing_clip> outgoing{};
	// The length of the transition and how much of it has gone (seconds of the world's or the unscaled clock).
	float blend = 0.0f;
	double blended = 0.0;
	// What the new binding blends against (detail::begin_blend_bases), handed over once it is bound.
	std::shared_ptr<const bound_timeline> bases_against{};
	bool bases_due = false;
	// The clips an interrupted transition played: let go once the new clip wrote its first frame.
	std::vector<outgoing_clip> retiring{};
	std::vector<tween_state> tweens{};
	// Counts the starts of the clip and of the tweens, to order their writes.
	std::uint64_t starts = 0;
	std::uint64_t clip_started = 0;

	timeline_player_runtime() = default;
	timeline_player_runtime(const timeline_player_runtime&) = delete;
	timeline_player_runtime& operator=(const timeline_player_runtime&) = delete;
	// The counter is the layer's: a world goes before its layer (context_manager::destroy_layer erases the layer's sets
	// first and asserts none outlives it, ~context_manager clears the sets before the layers), so it is still there.
	~timeline_player_runtime()
	{
		const bool tween_warns = std::ranges::any_of(tweens,
			[](const tween_state& tween) { return tween.errors_fingerprint != 0; });
		if ((!load_error.empty() || errors_seen > 0 || transition_error || tween_warns) && problems_generation) {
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
		// The id of the last tween started in the world.
		std::uint64_t last_tween = 0;
	};

	// The transform tracks of the player's clip, of the clip a transition leaves and of its tweens write `node`.
	bool writes_node(const scn::timeline_player_runtime& runtime, entt::entity node)
	{
		const auto in = [node](const std::shared_ptr<scn::bound_timeline>& bound) {
			if (!bound) {
				return false;
			}
			const std::vector<entt::entity> targets = scn::animated_trs_targets(*bound);
			return std::ranges::find(targets, node) != targets.end();
		};
		if ((runtime.writing && in(runtime.bound)) || (runtime.outgoing && in(runtime.outgoing->bound))
			|| std::ranges::any_of(runtime.retiring, [&in](const scn::timeline_player_runtime::outgoing_clip& clip) { return in(clip.bound); })) {
			return true;
		}
		return std::ranges::any_of(runtime.tweens, [&in](const scn::timeline_player_runtime::tween_state& tween) { return in(tween.bound); });
	}

	bool still_animates(const entt::registry& reg, const timeline_world& world, entt::entity released, entt::entity node)
	{
		for (const auto& [other, runtime] : world.bound) {
			if (other == released || !runtime) {
				continue;
			}
			const auto* player = reg.try_get<scn::timeline_player>(other);
			if (!player || player->runtime != runtime) {
				continue;
			}
			if (writes_node(*runtime, node)) {
				return true;
			}
		}
		return false;
	}

	// Lets go of the clip a transition left: what its preview kept goes back where no other binding of the world still
	// holds it (the new clip's tracks on the same field hold it on), and animated_trs comes off its nodes unless the
	// player (when `keep_own`) or another one still writes them.
	void release_clip(entt::registry& reg, const timeline_world& world, entt::entity player, scn::timeline_player_runtime& runtime,
		scn::timeline_player_runtime::outgoing_clip out, bool keep_own)
	{
		if (!out.bound) {
			return;
		}
		if (out.previewing) {
			scn::restore_originals(*out.bound, reg);
			scn::keep_originals(*out.bound, false);
		}
		for (const entt::entity node : scn::animated_trs_targets(*out.bound)) {
			if (!reg.valid(node) || !reg.all_of<scn::animated_trs>(node) || (keep_own && writes_node(runtime, node))
				|| still_animates(reg, world, player, node)) {
				continue;
			}
			reg.remove<scn::animated_trs>(node);
		}
	}

	void release_retiring(entt::registry& reg, const timeline_world& world, entt::entity player, scn::timeline_player_runtime& runtime, bool keep_own)
	{
		while (!runtime.retiring.empty()) {
			scn::timeline_player_runtime::outgoing_clip out = std::move(runtime.retiring.back());
			runtime.retiring.pop_back();
			release_clip(reg, world, player, runtime, std::move(out), keep_own);
		}
	}

	// The transition is over or given up: the clip it left goes, the new clip blends no more.
	void end_transition(entt::registry& reg, const timeline_world& world, entt::entity player, scn::timeline_player_runtime& runtime, bool keep_own)
	{
		runtime.blending = false;
		runtime.blend = 0.0f;
		runtime.blended = 0.0;
		runtime.bases_against.reset();
		runtime.bases_due = false;
		if (runtime.bound) {
			scn::detail::end_blend_bases(*runtime.bound);
		}
		if (runtime.outgoing) {
			scn::timeline_player_runtime::outgoing_clip out = std::move(*runtime.outgoing);
			runtime.outgoing.reset();
			release_clip(reg, world, player, runtime, std::move(out), keep_own);
		}
		release_retiring(reg, world, player, runtime, keep_own);
	}

	// Ends what the binding wrote: a preview's kept values go back (EPIC-83 section 9.1: a preview never changes the level),
	// then animated_trs comes off the nodes its transform tracks wrote, except a node another player still writes: its
	// channels are written again every frame, so that player keeps the node out of a save on its own.
	void release_targets(entt::registry& reg, const timeline_world& world, entt::entity player, scn::timeline_player_runtime& runtime)
	{
		const bool was_writing = runtime.writing;
		runtime.pending.reset();
		end_transition(reg, world, player, runtime, was_writing);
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
			if (reg.valid(node) && reg.all_of<scn::animated_trs>(node) && !writes_node(runtime, node) && !still_animates(reg, world, player, node)) {
				reg.remove<scn::animated_trs>(node);
			}
		}
	}

	// A tween goes: animated_trs comes off its node unless the player or another one still writes it.
	void release_tween(entt::registry& reg, const timeline_world& world, entt::entity player, scn::timeline_player_runtime& runtime,
		std::size_t index)
	{
		const std::shared_ptr<scn::bound_timeline> bound = std::move(runtime.tweens[index].bound);
		const bool warned = runtime.tweens[index].errors_fingerprint != 0;
		runtime.tweens.erase(runtime.tweens.begin() + static_cast<std::ptrdiff_t>(index));
		if (warned) {
			problems_changed(runtime);
		}
		if (!bound) {
			return;
		}
		for (const entt::entity node : scn::animated_trs_targets(*bound)) {
			if (reg.valid(node) && reg.all_of<scn::animated_trs>(node) && !writes_node(runtime, node) && !still_animates(reg, world, player, node)) {
				reg.remove<scn::animated_trs>(node);
			}
		}
	}

	void release_tweens(entt::registry& reg, const timeline_world& world, entt::entity player, scn::timeline_player_runtime& runtime)
	{
		while (!runtime.tweens.empty()) {
			release_tween(reg, world, player, runtime, runtime.tweens.size() - 1);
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
			release_tweens(reg, world, entity, *runtime);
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
			mix(error.warning ? 1 : 0);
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

	// A step of the transition by `clock` seconds: the clip it leaves goes on and writes first, whole, its steps only in the
	// first half. The weight of the new clip (1: the transition is over).
	float transition_step(scn::timeline_player_runtime& runtime, const scn::timeline_bind_context& incoming, const scn::timeline_frame& frame, float clock)
	{
		runtime.blended += clock;
		const float weight = runtime.blend > 0.0f ? static_cast<float>(std::clamp(runtime.blended / runtime.blend, 0.0, 1.0)) : 1.0f;
		if (weight >= 1.0f || !runtime.outgoing || !runtime.outgoing->bound) {
			return weight;
		}
		scn::timeline_player_runtime::outgoing_clip& out = *runtime.outgoing;
		const std::shared_ptr<scn::timeline_desc> timeline = out.handle.get();
		if (!timeline) {
			return weight;
		}
		out.time += static_cast<double>(clock) * static_cast<double>(out.speed);
		scn::timeline_bind_context ctx = incoming;
		ctx.timeline = timeline;
		if (frame.editing && !out.previewing) {
			scn::keep_originals(*out.bound, true);
			out.previewing = true;
		}
		scn::apply_timeline(*out.bound, ctx, static_cast<float>(scn::timeline_local_time(scn::wrap_of(out.wrap, timeline->wrap), timeline->duration, out.time)),
			1.0f, weight < 0.5f);
		return weight;
	}

	// The clip a blend asked for is loaded: it becomes the clip that plays, the one that played is left. A clip that had
	// ended, or was in a transition itself (then both clips of that one), is let go after the new clip's first frame, which
	// blends from the values the fields hold: a game may have moved them since the end.
	void start_transition(scn::timeline_player& player, scn::timeline_player_runtime& runtime)
	{
		scn::timeline_player_runtime::pending_clip next = std::move(*runtime.pending);
		runtime.pending.reset();
		scn::timeline_player_runtime::outgoing_clip current{ player.clip, runtime.handle, runtime.bound, player.time, player.speed, runtime.previewing,
			player.wrap };
		std::shared_ptr<const scn::bound_timeline> against;
		if (runtime.blending || runtime.ended) {
			if (runtime.outgoing) {
				runtime.retiring.push_back(std::move(*runtime.outgoing));
				runtime.outgoing.reset();
			}
			runtime.retiring.push_back(std::move(current));
		} else {
			against = current.bound;
			runtime.outgoing = std::move(current);
		}
		// The pause the player is in stays; a seek asked while the clip loaded is where it starts.
		player.clip = next.clip;
		player.speed = next.speed;
		player.time = next.seek.value_or(0.0);
		if (next.wrap) {
			player.wrap = *next.wrap;
		}
		player.playing = true;
		runtime.ended = false;
		runtime.loaded_clip = next.clip;
		runtime.requested = true;
		runtime.handle = std::move(next.handle);
		runtime.bound.reset();
		runtime.previewing = false;
		runtime.writing = false;
		runtime.scrub = false;
		runtime.scrubbed = false;
		runtime.errors_seen = 0;
		runtime.errors_fingerprint = 0;
		runtime.warned_passes = false;
		runtime.fresh = true;
		runtime.start_at_end = next.speed < 0.0f && !next.seek;
		runtime.clip_started = next.started;
		runtime.blending = true;
		runtime.blend = next.blend;
		runtime.blended = 0.0;
		runtime.bases_against = std::move(against);
		runtime.bases_due = true;
		problems_changed(runtime);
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

	scn::timeline_crossings crossings_of(const scn::timeline_desc& timeline, scn::timeline_wrap wrap, double from, double to, bool from_included)
	{
		scn::timeline_crossings out;
		const double length = timeline.duration;
		if (!(length > 0.0) || timeline.events.empty() || !std::isfinite(from) || !std::isfinite(to)) {
			return out;
		}
		if (wrap == scn::timeline_wrap::once) {
			from = std::clamp(from, 0.0, length);
			to = std::clamp(to, 0.0, length);
		}
		if (from == to && !from_included) {
			return out;
		}
		const bool forward = to >= from;
		// The cap counts the distance played, in whole runs: 0.9 -> 4.1 of a 1 s loop is 3.2 runs, under the cap, though it
		// touches five of them. What lies past the cap is dropped, counted in whole runs.
		const double reach = static_cast<double>(scn::k_timeline_max_passes) * length;
		if (std::abs(to - from) > reach) {
			out.skipped_passes = static_cast<std::size_t>(std::ceil((std::abs(to - from) - reach) / length));
			to = forward ? from + reach : from - reach;
		}
		const double low = std::min(from, to);
		const double high = std::max(from, to);
		std::int64_t first_pass = static_cast<std::int64_t>(std::floor(low / length));
		std::int64_t last_pass = static_cast<std::int64_t>(std::floor(high / length));
		if (wrap == scn::timeline_wrap::once) {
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
				const scn::timeline_marker& marker = timeline.events[i];
				if (marker.invalid) {
					continue;
				}
				const double local = marker.time;
				const bool mirrored = wrap == scn::timeline_wrap::ping_pong && odd(pass);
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
			const bool held = player.preview && (player.playing || scrub
				|| (player.runtime && (player.runtime->scrubbed || player.runtime->blending || player.runtime->pending)));
			if (!held) {
				if (player.runtime && (player.runtime->writing || player.runtime->previewing)) {
					release_targets(reg, world, entity, *player.runtime);
				}
				return;
			}
		}
		// `playing` set false by hand during a transition (not by the clip's end) stops it like stop_timeline.
		if (player.runtime && !player.playing && !player.runtime->ended && (player.runtime->blending || player.runtime->pending)) {
			player.runtime->pending.reset();
			end_transition(reg, world, entity, *player.runtime, true);
		}
		// A transition goes on its own clock while the new clip holds its end, and a blend still loading is asked about
		// while the old clip holds its end: only a pause stops them (a seek asked while it loads still hands over).
		const bool transition = player.runtime && player.runtime->blending && !player.paused;
		const bool waiting = player.runtime && player.runtime->pending && (!player.paused || player.runtime->pending->seek);
		if (!moving && !scrub && !transition && !waiting) {
			return;
		}
		scn::timeline_player_runtime& runtime = runtime_of(player);
		runtime.problems_generation = services.problems_generation;
		if (!runtime.requested || !(runtime.loaded_clip == player.clip) || (!runtime.bound && !runtime.handle.is_valid())) {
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
		if (runtime.pending) {
			scn::timeline_player_runtime::pending_clip& next = *runtime.pending;
			if (!next.requested) {
				next.handle = services.resources->require<scn::timeline_desc>(next.clip);
				next.requested = true;
			}
			if (next.handle.has_error()) {
				// The transition is given up: the clip that plays goes on.
				runtime.transition_error = scn::timeline_player_runtime::transition_problem{ next.clip, next.handle.error_text() };
				runtime.pending.reset();
				problems_changed(runtime);
			} else if (next.handle.get()) {
				start_transition(player, runtime);
			}
		}
		const std::shared_ptr<scn::timeline_desc> timeline = runtime.handle.get();
		if (!timeline) {
			if (runtime.handle.has_error()) {
				set_load_error(runtime, runtime.handle.error_text());
			}
			return;
		}
		set_load_error(runtime, {});

		const float dt = player.unscaled ? frame.unscaled_dt : frame.dt;
		const scn::timeline_wrap wrap = scn::wrap_of(player.wrap, timeline->wrap);
		bool finished = false;
		if (moving) {
			const double duration = timeline->duration;
			if (runtime.start_at_end) {
				runtime.start_at_end = false;
				if (wrap == scn::timeline_wrap::once) {
					player.time = duration;
				}
			}
			// A loop that became once (timeline_player::wrap) may hold a time runs away from the clip.
			const double from = wrap == scn::timeline_wrap::once ? std::clamp(player.time, 0.0, duration) : player.time;
			double to = from + static_cast<double>(dt) * static_cast<double>(player.speed);
			if (wrap == scn::timeline_wrap::once) {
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
					const scn::timeline_crossings crossings = crossings_of(*timeline, wrap, from, to, runtime.fresh);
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
		if (runtime.bases_due) {
			scn::detail::begin_blend_bases(*runtime.bound, std::move(runtime.bases_against));
			runtime.bases_against.reset();
			runtime.bases_due = false;
		}
		if (frame.editing && !runtime.previewing) {
			scn::keep_originals(*runtime.bound, true);
			runtime.previewing = true;
		}
		runtime.writing = true;
		const float weight = runtime.blending ? transition_step(runtime, ctx, frame, player.paused ? 0.0f : dt) : 1.0f;
		scn::apply_timeline(*runtime.bound, ctx, static_cast<float>(scn::timeline_local_time(wrap, timeline->duration, player.time)),
			weight, weight >= 0.5f);
		// The new clip wrote first, so what it writes too stays held by it when the clips it leaves let go.
		release_retiring(reg, world, entity, runtime, true);
		if (runtime.blending && weight >= 1.0f) {
			end_transition(reg, world, entity, runtime, true);
		}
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
			runtime.ended = true;
			if (!frame.editing && !frame.paused) {
				out.finished.push_back({ entity, player.clip });
			}
		}
	}

	scn::timeline_bind_context tween_context(entt::registry& reg, const timeline_world& world, entt::entity entity,
		const std::shared_ptr<scn::timeline_desc>& timeline)
	{
		scn::timeline_bind_context ctx;
		ctx.registry = &reg;
		ctx.root = entity;
		ctx.timeline = timeline;
		ctx.catalog = world.services.catalog;
		ctx.resources = world.services.resources;
		ctx.descs = world.services.descs;
		return ctx;
	}

	void take_start(scn::timeline_player_runtime::tween_state& tween, const scn::timeline_bind_context& ctx)
	{
		scn::timeline_track& track = tween.timeline->tracks.front();
		std::array<float, 4> now{};
		const std::size_t stride = scn::stride_of(track.type);
		if (scn::read_track(*tween.bound, ctx, 0, std::span<float>(now.data(), stride)) && !scn::detail::start_waits_for_material(*tween.bound, ctx, 0)) {
			std::copy_n(now.begin(), stride, track.values.begin());
			tween.start_waits = false;
		}
	}

	// The tweens of a player that started before its clip (`before_clip`) or after it. Play only: in Edit they hold.
	void run_tweens(entt::registry& reg, const timeline_world& world, entt::entity entity, scn::timeline_player& player,
		const scn::timeline_frame& frame, bool before_clip)
	{
		if (frame.editing || !player.runtime) {
			return;
		}
		scn::timeline_player_runtime& runtime = *player.runtime;
		const float dt = player.unscaled ? frame.unscaled_dt : frame.dt;
		for (std::size_t i = 0; i < runtime.tweens.size();) {
			scn::timeline_player_runtime::tween_state& tween = runtime.tweens[i];
			if ((tween.started < runtime.clip_started) != before_clip) {
				++i;
				continue;
			}
			if (tween.done) {
				release_tween(reg, world, entity, runtime, i);
				continue;
			}
			const double duration = tween.timeline->tracks.front().times.back();
			tween.time = std::min(tween.time + static_cast<double>(dt), duration);
			const scn::timeline_bind_context ctx = tween_context(reg, world, entity, tween.timeline);
			if (tween.start_waits) {
				take_start(tween, ctx);
			}
			// Its last value needs no start.
			if (!tween.start_waits || tween.time >= duration) {
				scn::apply_timeline(*tween.bound, ctx, static_cast<float>(tween.time));
			}
			// A material track warns or stops warning as the object's material changes (check_material).
			const std::size_t fingerprint = fingerprint_of(scn::bind_errors(*tween.bound));
			if (fingerprint != tween.errors_fingerprint) {
				tween.errors_fingerprint = fingerprint;
				problems_changed(runtime);
			}
			tween.done = tween.time >= duration;
			++i;
		}
	}

	SNK_DEPRECATED_USE_BEGIN
	void timeline_system(entt::registry& reg, const scn::delta_time& dt, const scn::unscaled_delta_time& unscaled,
		const scn::world_run_mode& mode, ecs::event_writer<scn::timeline_event>& events,
		ecs::event_writer<scn::timeline_finished>& finished, ecs::event_writer<scn::animation_finished>& animations)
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
		if (animations.bound()) {
			for (const auto& event : out.finished) {
				const auto* model = reg.try_get<scn::animation_collection_component>(event.entity);
				if (!model) {
					continue;
				}
				const auto clip = std::ranges::find_if(model->clips, [&](const scn::animation_clip_ref& one) { return one.timeline.get_tag() == event.clip; });
				if (clip != model->clips.end()) {
					animations.emit({ event.entity, clip->name });
				}
			}
		}
		if (finished.bound()) {
			for (auto& event : out.finished) {
				finished.emit(std::move(event));
			}
		}
	}
	SNK_DEPRECATED_USE_END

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
	return crossings_of(timeline, timeline.wrap, from, to, from_included);
}

bool scn::play_timeline(entt::registry& reg, entt::entity entity, const res::tag& clip, float speed)
{
	ASSERT_MSG(main_thread(), "play_timeline: main thread only");
	if (!reg.valid(entity) || !clip.is_valid() || !std::isfinite(speed)) {
		egLOG_WARN("timeline", "play_timeline '{}': no such entity, no clip or a speed that is no number", clip.view());
		return false;
	}
	timeline_player& player = reg.get_or_emplace<timeline_player>(entity);
	if (player.runtime) {
		// A blend still loading is given up: the clip that plays is the one this call starts from.
		player.runtime->pending.reset();
		if (player.runtime->transition_error) {
			player.runtime->transition_error.reset();
			problems_changed(*player.runtime);
		}
	}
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
	runtime.ended = false;
	runtime.clip_started = ++runtime.starts;
	runtime.fresh = true;
	runtime.scrub = false;
	runtime.start_at_end = speed < 0.0f;
	return true;
}

namespace
{
	// A transition into `clip` is asked for; false: no bound clip plays or holds its end, so there is nothing to blend from.
	bool ask_transition(entt::registry& reg, entt::entity entity, const res::tag& clip, float speed, float blend, std::optional<scn::timeline_player_wrap> wrap)
	{
		auto* player = reg.valid(entity) ? reg.try_get<scn::timeline_player>(entity) : nullptr;
		scn::timeline_player_runtime* runtime = player ? player->runtime.get() : nullptr;
		if (!runtime || !(blend > 0.0f) || !std::isfinite(blend) || !std::isfinite(speed) || !clip.is_valid()) {
			return false;
		}
		// The same blend asked again while its clip loads (a game may call it every frame).
		if (runtime->pending && runtime->pending->clip == clip) {
			runtime->pending->speed = speed;
			runtime->pending->blend = blend;
			if (wrap) {
				runtime->pending->wrap = wrap;
			}
			return true;
		}
		// Only a clip bound under its own name is left: a play of another clip this frame has not been.
		if (!(player->playing || runtime->ended) || player->clip == clip || !runtime->bound || !(runtime->loaded_clip == player->clip)) {
			return false;
		}
		if (runtime->transition_error) {
			runtime->transition_error.reset();
			problems_changed(*runtime);
		}
		scn::timeline_player_runtime::pending_clip next;
		next.clip = clip;
		next.speed = speed;
		next.blend = blend;
		next.wrap = wrap;
		next.started = ++runtime->starts;
		runtime->pending = std::move(next);
		return true;
	}
}

bool scn::play_timeline(entt::registry& reg, entt::entity entity, const res::tag& clip, float speed, float blend)
{
	ASSERT_MSG(main_thread(), "play_timeline: main thread only");
	return ask_transition(reg, entity, clip, speed, blend, {}) || play_timeline(reg, entity, clip, speed);
}

bool scn::play_timeline(entt::registry& reg, entt::entity entity, const res::tag& clip, float speed, float blend, timeline_player_wrap wrap)
{
	ASSERT_MSG(main_thread(), "play_timeline: main thread only");
	if (ask_transition(reg, entity, clip, speed, blend, wrap)) {
		return true;
	}
	if (!play_timeline(reg, entity, clip, speed)) {
		return false;
	}
	timeline_player& player = reg.get<timeline_player>(entity);
	const std::shared_ptr<timeline_desc> timeline = player.runtime && player.runtime->loaded_clip == clip ? player.runtime->handle.get() : nullptr;
	if (timeline && wrap_of(wrap, timeline->wrap) == timeline_wrap::once) {
		// The time played counts every round: as it is, the last round of a loop would be over at once.
		player.time = timeline_local_time(wrap_of(player.wrap, timeline->wrap), timeline->duration, player.time);
	}
	player.wrap = wrap;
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
		timeline_player_runtime& runtime = *player->runtime;
		runtime.scrub = false;
		runtime.scrubbed = false;
		runtime.ended = false;
		runtime.pending.reset();
		// The clip a transition leaves goes now; the new clip stops where it is.
		if (const auto* world = reg.ctx().find<timeline_world>(); world && runtime.blending) {
			end_transition(reg, *world, entity, runtime, true);
		}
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
	player->runtime->ended = false;
	return true;
}

bool scn::seek_timeline(entt::registry& reg, entt::entity entity, double time)
{
	ASSERT_MSG(main_thread(), "seek_timeline: main thread only");
	auto* player = reg.valid(entity) ? reg.try_get<timeline_player>(entity) : nullptr;
	if (!player || !std::isfinite(time)) {
		return false;
	}
	// A blend still loading: the new clip starts there; the clip that plays goes on.
	if (player->runtime && player->runtime->pending) {
		player->runtime->pending->seek = time;
		return true;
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
	// A blend still loading: the new clip plays at it; the clip that plays keeps its speed.
	if (player->runtime && player->runtime->pending) {
		player->runtime->pending->speed = speed;
		return true;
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
		auto* player = reg.try_get<timeline_player>(entity);
		if (!player) {
			continue;
		}
		const bool tweens = player->runtime && !player->runtime->tweens.empty();
		if (tweens) {
			run_tweens(reg, *world, entity, *player, frame, true);
		}
		advance(reg, *world, entity, *player, frame, out);
		if (tweens && (player = reg.try_get<timeline_player>(entity)) != nullptr) {
			run_tweens(reg, *world, entity, *player, frame, false);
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
		if (runtime.transition_error) {
			out.push_back({ entity, runtime.transition_error->clip, {}, runtime.transition_error->reason });
		}
		if (runtime.bound) {
			for (const timeline_bind_error& error : bind_errors(*runtime.bound)) {
				out.push_back({ entity, player.clip, error.pointer, error.reason, error.warning });
			}
		}
		// No file: the row names the field the tween was given, its one track's pointer means nothing to a person.
		for (const timeline_player_runtime::tween_state& tween : runtime.tweens) {
			if (!tween.bound) {
				continue;
			}
			for (const timeline_bind_error& error : bind_errors(*tween.bound)) {
				out.push_back({ entity, {}, tween.path, std::format("tween of '{}': {}", tween.component, error.reason),
					error.warning });
			}
		}
	}
	return out;
}


namespace
{
	scn::timeline_value_type type_of(const scn::tween_value& value)
	{
		switch (value.index()) {
		case 0: return scn::timeline_value_type::float_;
		case 1: return scn::timeline_value_type::vec2;
		case 2: return scn::timeline_value_type::vec3;
		case 3: return scn::timeline_value_type::vec4;
		default: return scn::timeline_value_type::quat;
		}
	}

	// In the order of a track's keys: a quat w, x, y, z.
	void append_numbers(const scn::tween_value& value, std::vector<float>& out)
	{
		std::visit([&out](const auto& v) {
			using value_type = std::decay_t<decltype(v)>;
			if constexpr (std::is_same_v<value_type, float>) {
				out.push_back(v);
			} else if constexpr (std::is_same_v<value_type, glm::quat>) {
				out.insert(out.end(), { v.w, v.x, v.y, v.z });
			} else {
				for (glm::length_t i = 0; i < value_type::length(); ++i) {
					out.push_back(v[i]);
				}
			}
		}, value);
	}

	scn::timeline_interp_kind kind_of(scn::tween_ease ease, bool quat)
	{
		switch (ease) {
		case scn::tween_ease::ease_in: return scn::timeline_interp_kind::ease_in;
		case scn::tween_ease::ease_out: return scn::timeline_interp_kind::ease_out;
		case scn::tween_ease::ease_in_out: return scn::timeline_interp_kind::ease_in_out;
		case scn::tween_ease::linear: break;
		}
		return quat ? scn::timeline_interp_kind::slerp : scn::timeline_interp_kind::linear;
	}

	scn::tween_id refuse(std::string* error, std::string reason)
	{
		if (error) {
			*error = std::move(reason);
		}
		return {};
	}
}

scn::tween_id scn::tween(entt::registry& reg, entt::entity entity, std::string_view component, std::string_view path,
	const tween_value& to, float duration, tween_ease ease, std::optional<tween_value> from, std::string* error)
{
	ASSERT_MSG(main_thread(), "tween: main thread only");
	if (!reg.valid(entity)) {
		return refuse(error, "no such entity");
	}
	if (!std::isfinite(duration) || duration < 0.0f) {
		return refuse(error, "the duration is not a number of seconds of 0 or more");
	}
	if (from && from->index() != to.index()) {
		return refuse(error, "`from` is of another kind than `to`");
	}
	// A tween would add a player to the level in Edit, and nothing moves it there.
	if (const auto* mode = reg.ctx().find<world_run_mode>(); mode && mode->mode == ecs::run_mode::edit) {
		return refuse(error, "tweens run in Play only");
	}
	auto* world = reg.ctx().find<timeline_world>();
	if (!world || !world->services.catalog || !world->services.resources) {
		return refuse(error, "the world has no layer to bind a tween in");
	}
	auto timeline = std::make_shared<timeline_desc>();
	timeline_track track;
	track.component = std::string{ component };
	track.path = std::string{ path };
	track.type = type_of(to);
	const bool quat = track.type == timeline_value_type::quat;
	// A tween of 0 seconds is its end key alone.
	if (duration > 0.0f) {
		track.times = { 0.0f, duration };
		timeline_interp interp;
		interp.kind = kind_of(ease, quat);
		track.interp.uniform = true;
		track.interp.segments = { interp };
		timeline->duration = duration;
	} else {
		track.times = { 0.0f };
		timeline->duration = 1.0f;
	}
	append_numbers(to, track.values);
	timeline->tracks.push_back(std::move(track));

	const timeline_bind_context ctx = tween_context(reg, *world, entity, timeline);
	auto bound = bind_timeline(ctx);
	const auto errors = bind_errors(*bound);
	if (const auto refused = std::ranges::find_if(errors, [](const timeline_bind_error& one) { return !one.warning; }); refused != errors.end()) {
		return refuse(error, std::format("'{}' of '{}': {}", path, component, refused->reason));
	}
	std::array<float, 4> now{};
	const std::size_t stride = stride_of(timeline->tracks.front().type);
	if (!read_track(*bound, ctx, 0, std::span<float>(now.data(), stride))) {
		return refuse(error, std::format("the entity has no '{}' to tween", component));
	}
	// The one clip that changes while it is bound: no other binding has it, and with too few values for its times it was
	// bound outside the one-pass runs, so its size is checked on every write.
	std::vector<float>& values = timeline->tracks.front().values;
	if (duration > 0.0f) {
		std::vector<float> start;
		if (from) {
			append_numbers(*from, start);
		} else {
			start.assign(now.begin(), now.begin() + static_cast<std::ptrdiff_t>(stride));
		}
		values.insert(values.begin(), start.begin(), start.end());
	}

	timeline_player& player = reg.get_or_emplace<timeline_player>(entity);
	timeline_player_runtime& runtime = runtime_of(player);
	runtime.problems_generation = world->services.problems_generation;
	// A binding that bound refuses nothing (above): what it reports are warnings, shown in Problems while it lives.
	const std::size_t warnings = fingerprint_of(errors);
	bool problems_moved = warnings != 0;
	if (const auto same = std::ranges::find_if(runtime.tweens, [&](const timeline_player_runtime::tween_state& other) {
			return other.component == component && other.path == path;
		}); same != runtime.tweens.end()) {
		problems_moved = problems_moved || same->errors_fingerprint != 0;
		// Its node is written by the new tween from the next frame: nothing comes off it.
		runtime.tweens.erase(same);
	}
	timeline_player_runtime::tween_state state;
	state.id = ++world->last_tween;
	state.component = std::string{ component };
	state.path = std::string{ path };
	state.timeline = std::move(timeline);
	state.bound = std::move(bound);
	state.started = ++runtime.starts;
	state.errors_fingerprint = warnings;
	state.start_waits = !from && duration > 0.0f && detail::start_waits_for_material(*state.bound, tween_context(reg, *world, entity, state.timeline), 0);
	runtime.tweens.push_back(std::move(state));
	if (problems_moved) {
		problems_changed(runtime);
	}
	world->bound[entity] = player.runtime;
	return tween_id{ runtime.tweens.back().id };
}

void scn::cancel_tween(entt::registry& reg, entt::entity entity, tween_id id)
{
	ASSERT_MSG(main_thread(), "cancel_tween: main thread only");
	auto* player = reg.valid(entity) ? reg.try_get<timeline_player>(entity) : nullptr;
	const auto* world = reg.ctx().find<timeline_world>();
	if (!player || !player->runtime || !world || !id) {
		return;
	}
	auto& tweens = player->runtime->tweens;
	const auto it = std::ranges::find(tweens, id.value, &timeline_player_runtime::tween_state::id);
	if (it != tweens.end()) {
		release_tween(reg, *world, entity, *player->runtime, static_cast<std::size_t>(it - tweens.begin()));
	}
}

void scn::cancel_tweens(entt::registry& reg, entt::entity entity)
{
	ASSERT_MSG(main_thread(), "cancel_tweens: main thread only");
	auto* player = reg.valid(entity) ? reg.try_get<timeline_player>(entity) : nullptr;
	const auto* world = reg.ctx().find<timeline_world>();
	if (player && player->runtime && world) {
		release_tweens(reg, *world, entity, *player->runtime);
	}
}

void scn::init_timeline_system(ecs::system_factory& factory)
{
	// Runs in Edit too, for the editor's preview: only a player with `preview` moves there.
	factory.register_system<timeline_system>("scn::timeline", { .phase = ecs::phase::update, .run_in_edit = true });
	// Right after the players, so the transform phase of the same frame sees the new local_transform.
	factory.register_system<timeline_trs_system>("scn::timeline_trs",
		{ .phase = ecs::phase::update, .after = { "scn::timeline" }, .run_in_edit = true });
}
