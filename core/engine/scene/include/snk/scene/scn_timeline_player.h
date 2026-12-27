#pragma once
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
#include <boost/json/value.hpp>
#include <entt/entity/entity.hpp>
#include <entt/entity/fwd.hpp>
#include <snk/common/snk_api.h>
#include <snk/model_codec/res_tag.h>
#include <snk/scene/scn_timeline_desc.h>

namespace desc { class desc_system; }
namespace ecs { class system_factory; }
namespace res { class resource_system; }

// The player of a timeline (.anim.desc), its systems and its events (EPIC-83 section 9, #1472 PR 3a).
namespace scn
{
	class component_catalog;

	// The engine's state of one player: the loaded timeline and its binding. Behind a pointer, not in the module ABI.
	struct timeline_player_runtime;

	// Plays `clip` on the entity it is on: an empty target of a track is that entity, any other the node ids below it.
	// `time` is the time played so far in seconds, never wrapped (a loop at 2.5 s of a 1 s clip holds 2.5); what is sampled
	// is timeline_local_time of it. A level holds it as a timeline_player_desc (clip, playing, paused, speed, unscaled, wrap);
	// `time` and `preview` are kept only by a world's snapshot (Play, a module reload), never in a level file.
	// - `paused`: a playing player that holds its time and pose (pause_timeline / resume_timeline).
	// - `unscaled`: the player takes unscaled_delta_time, so it moves while the game is paused. In the world's Pause the
	//   bus delivers nothing, so such a player sends no event there: what it crosses is dropped (as on a seek), and its
	//   end shows only as `playing` going false.
	// - `preview`: in Edit only a player with it binds and writes (the editor's preview), while it plays, is paused or was
	//   scrubbed; without it nothing is bound and no animated_trs is set. Before a preview first writes a field or a node,
	//   its value is kept; when the preview ends (preview cleared, stop_timeline, another clip, the player removed or its
	//   entity destroyed) the kept values are written back and animated_trs comes off, so a preview never changes the
	//   level. Play ignores the flag.
	// - `wrap` (#1474): once, loop or ping_pong for every clip this player plays, whatever the clip's file says; as_clip
	//   (the default) follows the clip. Played once, `time` is first brought into [0, duration]: a loop at 2.5 s of a 1 s
	//   clip that becomes once ends on the next frame, or goes back from the end.
	// A copy does not share the binding (EPIC-83 section 6.5): it binds by itself on its first frame, so the copy of a world
	// (Play) never writes into the entities of the original. A move takes the binding along.
	struct timeline_player
	{
		res::tag clip{};
		bool playing = false;
		bool paused = false;
		float speed = 1.0f;
		double time = 0.0;
		bool unscaled = false;
		bool preview = false;
		timeline_player_wrap wrap = timeline_player_wrap::as_clip;
		std::shared_ptr<timeline_player_runtime> runtime{};

		timeline_player() = default;
		timeline_player(const timeline_player& other)
			: clip(other.clip), playing(other.playing), paused(other.paused), speed(other.speed), time(other.time),
			  unscaled(other.unscaled), preview(other.preview), wrap(other.wrap)
		{
		}
		timeline_player& operator=(const timeline_player& other)
		{
			if (this != &other) {
				clip = other.clip;
				playing = other.playing;
				paused = other.paused;
				speed = other.speed;
				time = other.time;
				unscaled = other.unscaled;
				preview = other.preview;
				wrap = other.wrap;
				runtime.reset();
			}
			return *this;
		}
		timeline_player(timeline_player&&) noexcept = default;
		timeline_player& operator=(timeline_player&&) noexcept = default;
	};

	// An event of the world bus (WORLD_BUS.md): the player's time crossed the marker `name` of its clip in the direction it
	// plays (EPIC-83 section 9.3). `data` is the marker's JSON object as the file has it (null: none). Sent by
	// scn::timeline in phase update, never in Edit, never for a seek. `entity` (the player's) may be gone when it is
	// delivered: check registry.valid(entity). Part of the module API: its layout stays as it is.
	struct timeline_event
	{
		entt::entity entity = entt::null;
		res::tag clip{};
		std::string name{};
		boost::json::value data{};
	};

	// An event of the world bus: a clip played "once" reached its end (its start, played backwards) and its player
	// stopped there. Not sent for a loop or a ping_pong, nor for a player stopped before the end, nor in Edit or in the
	// world's Pause (the bus delivers nothing there): a player that ends there (an unscaled one, or one already at its
	// end) only shows it as `playing` going false.
	struct timeline_finished
	{
		entt::entity entity = entt::null;
		res::tag clip{};
	};

	// Their payloads in the bus journal (#605): {"entity":<id or null>,"clip":"<tag>"[,"name":"<marker>","data":<json>]}.
	SNK_API std::string timeline_event_json(const timeline_event& event);
	SNK_API std::string timeline_finished_json(const timeline_finished& event);

	// What a world's players bind against: its layer's catalog, resources and descs, and the layer's counter of their
	// problems (scene_layer::timeline_problems_generation; null: not counted). context_set attaches them to every world of
	// a layer; a world without them plays nothing (one warning).
	struct timeline_services
	{
		const component_catalog* catalog = nullptr;
		res::resource_system* resources = nullptr;
		desc::desc_system* descs = nullptr;
		std::uint64_t* problems_generation = nullptr;
	};
	SNK_API void attach_timeline_services(entt::registry& world, const timeline_services& services);

	// The time sampled for `time` played so far: once clamps to [0, duration], loop starts again at 0, ping_pong goes back
	// from the end.
	SNK_API double timeline_local_time(timeline_wrap wrap, float duration, double time);

	// The markers the time crosses from `from` to `to` (times played so far, as timeline_player::time), in the order they
	// are crossed: pass k is the k-th run over [0, duration] (negative going backwards), `marker` its index in events.
	// A marker fires when the time crosses it in the direction of play; `from` itself counts only when `from_included` (the
	// first frame after play). At the joint of two passes a marker at 0 and one at the duration fire once each; at the
	// turn of a ping_pong the marker there fires once. At most k_timeline_max_passes passes; `skipped_passes` counts the
	// rest. Invalid markers are skipped.
	inline constexpr std::size_t k_timeline_max_passes = 4;
	struct timeline_crossing
	{
		std::int64_t pass = 0;
		std::size_t marker = 0;
	};
	struct timeline_crossings
	{
		std::vector<timeline_crossing> crossed;
		std::size_t skipped_passes = 0;
	};
	SNK_API timeline_crossings crossed_markers(const timeline_desc& timeline, double from, double to, bool from_included);

	// Main thread only (asserted). Play: starts `clip` at 0 (at its end for a negative speed); the clip that already plays
	// keeps its time, takes the new speed and is no longer paused, so a game may call it every frame. Adds the player when
	// the entity has none. False, with a WARN "timeline": no such entity, an invalid tag, or a non-finite speed.
	SNK_API bool play_timeline(entt::registry& reg, entt::entity entity, const res::tag& clip, float speed = 1.0f);
	// The same with a transition of `blend` seconds (EPIC-83 section 9.4, #1472 PR 3b), when another clip plays, or ended by
	// itself and holds its end (#1475: the blend starts from what the fields hold then), and has been bound. Until the new clip is loaded the clip that plays goes on as it was (also when it reaches its end
	// meanwhile: played once, it sends its timeline_finished then); when it cannot load, the transition is given up (the reason shows in timeline_player_problems) and the
	// old clip plays on. seek_timeline and set_timeline_speed called meanwhile are kept for the new clip, which starts at
	// that time and speed; a pause stays, and the clip is handed over while paused only when a seek was asked. From the frame the new clip is
	// bound, the player's `clip`, `time` and `speed` are the new clip's and the old one goes on at its own time and speed
	// under it, sending no event and no timeline_finished (a "once" clip left that way never sends its end). Over the blend,
	// counted on the player's clock (the world's, or the unscaled one) whether the new clip still plays or holds its end,
	// the new clip's share of a field both write grows from 0 to 1 (float, vector and color lerp, a quat slerps; an enum,
	// tag or bool switches at the middle); a field only the new clip writes goes the same way from what it held when the
	// new clip first wrote it, so no value depends on how the frames are cut; a field only the old clip writes keeps what
	// it wrote last (a preview puts it back). Then the old clip is let go. pause_timeline holds the transition with the
	// pose; stop_timeline, or `playing` set false by hand, lets the old clip go at once. A blend asked while another is still going blends every field the
	// new clip writes from the values the two clips left, which are let go (in a preview, an enum, tag or bool field
	// the new clip has not written yet, before the middle, goes back to its kept value until it does). Another play while the new clip still loads
	// gives the blend up first (the same blend asked again keeps it, with its own speed over one set_timeline_speed gave
	// meanwhile). A seek of a paused player hands the loaded clip over at weight 0, so the old pose stays until resume. Blend 0, not a number, or no such clip (stop_timeline too): the
	// call above. Not kept in a copy of the player (Play): the copy plays the new clip alone.
	SNK_API bool play_timeline(entt::registry& reg, entt::entity entity, const res::tag& clip, float speed, float blend);
	// The same, and the player's `wrap` becomes `wrap` with the new clip (#1475): the clip it leaves goes on with the wrap it
	// had, so a loop goes over into a clip played once and back. The clip that already plays goes on; a loop that becomes
	// once plays its round to the end. Blend 0: at once.
	SNK_API bool play_timeline(entt::registry& reg, entt::entity entity, const res::tag& clip, float speed, float blend,
		timeline_player_wrap wrap);
	// Stops where it is (time kept); a preview ends. False: no player.
	SNK_API bool stop_timeline(entt::registry& reg, entt::entity entity);
	// Holds the time and the pose of a playing player. False: no player, or it does not play.
	SNK_API bool pause_timeline(entt::registry& reg, entt::entity entity);
	// Plays on from the time it holds (paused or stopped), sending no event for the point it starts from. False: no player
	// or no clip.
	SNK_API bool resume_timeline(entt::registry& reg, entt::entity entity);
	// Sets the time played so far; sends no event, the next frame goes on from there. A player that does not move (stopped
	// or paused) writes the pose of that time once on the next frame (a scrub). While a blend's clip loads the time is
	// kept for it (play_timeline with a blend). False: no player, a non-finite time.
	SNK_API bool seek_timeline(entt::registry& reg, entt::entity entity, double time);
	// While a blend's clip loads the speed is kept for it (play_timeline with a blend). False: no player, a non-finite
	// speed.
	SNK_API bool set_timeline_speed(entt::registry& reg, entt::entity entity, float speed);

	// One frame of every player of a world, in the order of their node paths (entities without one after them, by id), so
	// "the last one wins" and the order of the events do not depend on the pool. What the system scn::timeline runs.
	struct timeline_frame
	{
		float dt = 0.0f;
		float unscaled_dt = 0.0f;
		bool editing = false;
		// The world is in Pause: no event goes on the bus.
		bool paused = false;
	};
	struct timeline_frame_output
	{
		std::vector<timeline_event> events;
		std::vector<timeline_finished> finished;
	};
	SNK_API void update_timeline_players(entt::registry& reg, const timeline_frame& frame, timeline_frame_output& out);

	// What the players of a world cannot play (EPIC-83 section 12, the Problems source "anim"): a clip that did not
	// load, and each track the binding switched off, at its pointer into the clip's file. Also what the binding of a
	// live tween warns about (#1537): no clip, `pointer` = the field's path, `reason` = "tween of '<component>':
	// <reason>"; the row goes with the tween (its end, cancel_tween[s], a tween of the same field, the player gone).
	struct timeline_player_problem
	{
		entt::entity entity = entt::null;
		res::tag clip{};
		std::string pointer{};
		std::string reason{};
		// Appended (#1473): timeline_bind_error::warning.
		bool warning = false;
	};
	// The counter that tells a reader when to ask again is the layer's (scene_layer::timeline_problems_generation): it grows
	// whenever a player of the layer's worlds gets, loses or changes a problem (its tweens' warnings too), or changes
	// its clip.
	SNK_API std::vector<timeline_player_problem> timeline_player_problems(const entt::registry& reg);

	// scn::timeline (phase update, run_in_edit) moves the players and writes their tracks; scn::timeline_trs right after it
	// builds local_transform from animated_trs (finish_transforms), before the transform phase.
	SNK_API void init_timeline_system(ecs::system_factory& factory);
}
