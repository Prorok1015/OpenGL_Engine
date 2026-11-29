#include <snk/scene/scn_timeline_player_desc.h>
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
	reg.emplace_or_replace<timeline_player>(e, std::move(player));
}

void scn::patch_timeline_player(entt::registry& reg, entt::entity e, const timeline_player_desc& desc)
{
	if (!reg.all_of<timeline_player>(e)) {
		assemble_timeline_player(reg, e, desc, {});
		return;
	}
	reg.patch<timeline_player>(e, [&desc](timeline_player& player) {
		if (!(player.clip == desc.clip)) {
			player.clip = desc.clip;
			player.time = 0.0;
		}
		player.playing = desc.playing;
		player.paused = desc.paused;
		player.speed = desc.speed;
		player.unscaled = desc.unscaled;
	});
}
