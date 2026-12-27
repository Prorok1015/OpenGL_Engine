#include <snk/scene/scn_animation.h>
#include <snk/scene/scn_animation_collection_desc.h>
#include <snk/scene/scn_timeline_desc.h>
#include <snk/scene/scn_timeline_player.h>
#include <snk/common/logger/engine_log.h>
#include <boost/json.hpp>
#include <entt/entt.hpp>
#include <cmath>
#include <string>

SNK_DEPRECATED_USE_BEGIN
std::string scn::animation_finished_json(const animation_finished& event)
{
	boost::json::object out;
	if (event.entity == entt::null) {
		out["entity"] = nullptr;
	} else {
		out["entity"] = entt::to_integral(event.entity);
	}
	out["clip"] = event.clip;
	return boost::json::serialize(out);
}
SNK_DEPRECATED_USE_END

bool scn::play_animation(entt::registry& reg, entt::entity entity, std::string_view clip_name, bool loop, float speed)
{
	const auto* collection = reg.valid(entity) ? reg.try_get<animation_collection_component>(entity) : nullptr;
	if (!collection) {
		egLOG_WARN("animation", "play_animation '{}': no animation collection on entity {}; pass the model root that holds it",
			clip_name, entt::to_integral(entity));
		return false;
	}
	if (!std::isfinite(speed) || speed < 0.0f) {
		egLOG_WARN("animation", "play_animation '{}' on entity {}: speed {} is not a finite value >= 0", clip_name,
			entt::to_integral(entity), speed);
		return false;
	}
	const animation_clip_ref* clip = collection->find(clip_name);
	if (!clip) {
		egLOG_WARN("animation", "play_animation: no clip '{}' in the animation collection of entity {}", clip_name,
			entt::to_integral(entity));
		return false;
	}
	if (!clip->timeline.get_tag().is_valid()) {
		egLOG_WARN("animation", "play_animation: clip '{}' of entity {} has no .anim.desc: import the model again or migrate the project",
			clip_name, entt::to_integral(entity));
		return false;
	}
	if (!play_timeline(reg, entity, clip->timeline.get_tag(), speed)) {
		return false;
	}
	timeline_player& player = reg.get<timeline_player>(entity);
	if (!loop && clip->timeline.is_ready()) {
		// The time played counts every round: as it is, the last round of a loop would be over at once.
		player.time = timeline_local_time(wrap_of(player.wrap, clip->timeline->wrap), clip->timeline->duration, player.time);
	}
	player.wrap = loop ? timeline_player_wrap::loop : timeline_player_wrap::once;
	return true;
}
