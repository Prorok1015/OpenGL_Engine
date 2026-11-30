#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <entt/entity/entity.hpp>
#include <entt/entity/fwd.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>
#include <snk/common/snk_api.h>

// A tween from code (EPIC-83 section 9.6, #1472 PR 3b): a timeline of one track and two keys, made in memory, played by
// the entity's timeline_player next to its clip.
namespace scn
{
	// What a tween goes to (and from): the kind must fit the field, a vec4 also fits a color.
	using tween_value = std::variant<float, glm::vec2, glm::vec3, glm::vec4, glm::quat>;

	// A tween of one entity; 0: none (a tween that could not start).
	struct tween_id
	{
		std::uint64_t value = 0;
		explicit operator bool() const { return value != 0; }
		bool operator==(const tween_id&) const = default;
	};

	// How the tween goes from `from` to `to`: the CSS curves of the timeline's interp (a quat slerps along them).
	enum class tween_ease : std::uint8_t { linear, ease_in, ease_in_out, ease_out };

	// Main thread only (asserted). Tweens the field at `path` of `component` (a catalog name, or "transform" with /position,
	// /rotation or /scale) of `entity` to `to` over `duration` seconds of the world's clock (unscaled_delta_time when the
	// entity's player is `unscaled`), from `from` or else from what the field holds now. The track is bound at once: an
	// address that does not resolve, a value that does not fit the field, or an entity without that component gives 0 and,
	// with `error`, the reason. Adds a timeline_player when the entity has none; a second tween of the same field replaces
	// the first. A tween started after the player's clip writes after it (the last one started wins). In a world in Edit
	// the call is refused ("tweens run in Play only") and adds nothing. Tweens do not move while the world is paused
	// unless the player is unscaled, send no events, and are not kept in a copy of the player; destroying the entity or
	// removing its player ends them. A duration of 0 writes `to` on the next frame. At its end the tween writes `to` and
	// goes. What its binding only warns about (a material parameter the object's material does not draw) is not
	// refused: it shows in timeline_player_problems while the tween lives.
	SNK_API tween_id tween(entt::registry& reg, entt::entity entity, std::string_view component, std::string_view path,
		const tween_value& to, float duration, tween_ease ease = tween_ease::linear, std::optional<tween_value> from = {},
		std::string* error = nullptr);
	// Ends a tween where it is: the field keeps what it was given last. Nothing for an unknown id or one already over.
	SNK_API void cancel_tween(entt::registry& reg, entt::entity entity, tween_id id);
	// Ends every tween of the entity.
	SNK_API void cancel_tweens(entt::registry& reg, entt::entity entity);
}
