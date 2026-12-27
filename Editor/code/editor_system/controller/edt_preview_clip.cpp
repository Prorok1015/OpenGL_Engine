#include "edt_preview_clip.h"
#include <snk/scene/scn_timeline_player.h>
#include <entt/entt.hpp>
#include <cmath>
#include <unordered_map>

namespace
{
	struct previewed_clip
	{
		res::tag own;
		res::tag shown;
	};

	// In the ctx of the world: it goes with its players.
	struct previewed_clips
	{
		std::unordered_map<entt::entity, previewed_clip> by_entity;
	};
}

res::tag edt::own_clip_of(const entt::registry& reg, entt::entity entity, const scn::timeline_player& player)
{
	const auto* clips = reg.ctx().find<previewed_clips>();
	if (!clips) return player.clip;
	const auto found = clips->by_entity.find(entity);
	// A player replaced since (an edit of its component) has its clip from the desc.
	return found != clips->by_entity.end() && found->second.shown == player.clip ? found->second.own : player.clip;
}

void edt::show_preview_clip(entt::registry& reg, entt::entity entity, scn::timeline_player& player, const res::tag& clip)
{
	put_own_clip_back(reg, entity, player);
	if (player.clip == clip) return;
	reg.ctx().emplace<previewed_clips>().by_entity[entity] = previewed_clip{ player.clip, clip };
	player.clip = clip;
}

void edt::put_own_clip_back(entt::registry& reg, entt::entity entity, scn::timeline_player& player)
{
	auto* clips = reg.ctx().find<previewed_clips>();
	if (!clips) return;
	player.clip = own_clip_of(reg, entity, player);
	clips->by_entity.erase(entity);
}

void edt::drop_temporary_player(entt::registry& reg, entt::entity entity)
{
	if (!reg.all_of<preview_temporary_player>(entity)) return;
	reg.remove<preview_temporary_player>(entity);
	const auto* player = reg.try_get<scn::timeline_player>(entity);
	// One with a clip of its own is not the preview's any more: a component of the level took its place.
	if (player && (!player->clip.is_valid() || player->clip.view().starts_with("memory://editor/timeline/"))) {
		reg.remove<scn::timeline_player>(entity);
	}
}

double edt::held_time(scn::timeline_wrap wrap, float duration, double at)
{
	if (at < duration) return at;
	return wrap == scn::timeline_wrap::loop ? std::nextafter(static_cast<double>(duration), 0.0) : duration;
}
