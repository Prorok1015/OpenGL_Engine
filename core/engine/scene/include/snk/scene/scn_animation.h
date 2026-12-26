#pragma once
#include <entt/entity/entity.hpp>
#include <entt/fwd.hpp>
#include <string>
#include <string_view>
#include <snk/common/deprecated_use.h>
#include <snk/common/snk_api.h>

namespace scn
{
	// An event of the world bus (WORLD_BUS.md): scn::timeline_finished with the name the clip has in the model's
	// animation_collection_component. Sent the same frame by the same rules (scn_timeline_player.h), for a clip of the
	// collection alone. `entity` is the model root, as given to play_animation; it may be destroyed by the time the event is
	// delivered: check registry.valid(entity). Goes with play_animation (#1566). Part of the module API: its layout stays as
	// it is.
	struct [[deprecated("scn::timeline_finished; removed at the next major of SNK_MODULE_API_VERSION")]] animation_finished
	{
		entt::entity entity = entt::null;
		std::string clip;
	};

	// Its payload in the bus journal (#605): {"entity":<entt id as a number, null for entt::null>,"clip":"<name>"}.
	SNK_DEPRECATED_USE_BEGIN
	[[deprecated("scn::timeline_finished_json; removed at the next major of SNK_MODULE_API_VERSION")]]
	SNK_API std::string animation_finished_json(const animation_finished& event);
	SNK_DEPRECATED_USE_END

	// scn::play_timeline with a clip of the entity's animation_collection_component by its name (#1566 removes it: a game
	// calls play_timeline). `entity` is the one holding the collection (the model root), never one of its nodes. Main thread
	// only.
	// - Another clip, or this clip once it stopped (a clip without loop that reached its end), starts from 0.
	// - This clip while it plays keeps its time and takes the new `loop` and `speed`, so a game may call it every frame. A
	//   loop that is told to play once goes on to the end of the round it is in.
	// - `loop` sets the player's `wrap`: loop or once.
	// - `speed` 0 holds the pose.
	// It writes timeline_player and adds one when there is none: a system calling it needs the registry.
	// False, with a WARN "animation", and the player unchanged: no collection on `entity`, no clip named `clip` or no
	// .anim.desc for it, or a negative or non-finite `speed`.
	[[deprecated("scn::play_timeline; removed at the next major of SNK_MODULE_API_VERSION")]]
	SNK_API bool play_animation(entt::registry& reg, entt::entity entity, std::string_view clip, bool loop = true,
		float speed = 1.0f);
}
