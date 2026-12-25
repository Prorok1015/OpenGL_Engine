#include <snk/scene/scn_timeline_player_desc.h>
#include <snk/scene/scn_time.h>
#include <snk/scene/scn_timeline_player.h>
#include <entt/entt.hpp>
#include <utility>

void scn::assemble_timeline_player(entt::registry& reg, entt::entity e, const timeline_player_desc& desc, std::string_view)
{
	timeline_player player;
	player.clip = desc.clip;
	player.playing = desc.playing;
	player.paused = desc.paused;
	player.speed = desc.speed;
	player.unscaled = desc.unscaled;
	player.wrap = desc.wrap;
	reg.emplace_or_replace<timeline_player>(e, std::move(player));
}

void scn::patch_timeline_player(entt::registry& reg, entt::entity e, const timeline_player_desc& desc)
{
	if (!reg.all_of<timeline_player>(e)) {
		assemble_timeline_player(reg, e, desc, {});
		return;
	}
	// In Play the game may have stopped or paused the player: a reload of its desc does not undo that.
	const auto* mode = reg.ctx().find<world_run_mode>();
	const bool editing = !mode || mode->mode == ecs::run_mode::edit;
	reg.patch<timeline_player>(e, [&desc, editing](timeline_player& player) {
		if (!(player.clip == desc.clip)) {
			// Another clip is another binding: letting the runtime go releases the old one (the world's replace signal) and the
			// next frame starts the new clip afresh.
			player.clip = desc.clip;
			player.time = 0.0;
			player.runtime.reset();
		}
		if (editing) {
			// A preview plays whatever the desc says about autoplay (timeline.preview started it).
			if (!player.preview) player.playing = desc.playing;
			player.paused = desc.paused;
		}
		player.speed = desc.speed;
		player.unscaled = desc.unscaled;
		player.wrap = desc.wrap;
	});
}
