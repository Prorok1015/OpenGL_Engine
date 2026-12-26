#pragma once
#include <snk/model_codec/res_tag.h>
#include <entt/entity/entity.hpp>
#include <entt/entity/fwd.hpp>

namespace scn { struct timeline_player; }

namespace edt
{
	// timeline.preview {clip} (#1474): a preview may play another clip than the player's. The world keeps the player's own one
	// meanwhile, and whoever ends the preview puts it back.

	// The clip `player` of `entity` plays outside its preview.
	res::tag own_clip_of(const entt::registry& reg, entt::entity entity, const scn::timeline_player& player);

	// `player` shows `clip` from now on; its own clip is remembered until put_own_clip_back.
	void show_preview_clip(entt::registry& reg, entt::entity entity, scn::timeline_player& player, const res::tag& clip);
	void put_own_clip_back(entt::registry& reg, entt::entity entity, scn::timeline_player& player);
}
