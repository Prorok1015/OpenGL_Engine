#pragma once
#include <snk/common/snk_api.h>
#include <snk/model_codec/res_tag.h>
#include <entt/entity/fwd.hpp>
#include <array>
#include <cstdint>

// Sounds of the game (EPIC-75 section 7, #1972). Main thread, from any system, bus subscriber or observer.
//
// A sound belongs to the set of worlds `world` is in: it ends when the set goes or its level is replaced, and stands while the
// set is paused. Each call only queues a command, carried out after the frame's update. Nothing here tells whether a sound
// plays or has ended: that depends on the device and on loading, and a recorded game must replay without either.
// The calls return false (play: an empty id) where nothing sounds: in Edit, in a preview, for a world of no set, and past the
// limit of commands in one frame. The log says so once.
namespace aud
{
	// A sound play() started, within its set of worlds. Empty: none.
	struct voice_id
	{
		std::uint64_t value = 0;

		explicit operator bool() const { return value != 0; }
		bool operator==(const voice_id&) const = default;
	};

	struct play_params
	{
		// Multipliers of the sound's own values; the volume is kept within 0..4, the pitch within 0.25..4.
		float volume = 1.f;
		float pitch = 1.f;
		float fade_in_seconds = 0.f;
		// Later fields go here: the struct crosses the module boundary by reference and keeps its size. Leave it zero.
		std::array<std::uint32_t, 5> reserved{};
	};

	// `sound`: a `*.sound.desc`. A sound still loading starts once it is loaded; a short one more than 250 ms late does not start.
	SNK_API voice_id play(const entt::registry& world, const res::tag& sound, const play_params& params = {});
	// Also a sound that has not started yet. True for one that has ended already.
	SNK_API bool stop(const entt::registry& world, voice_id voice, float fade_seconds = 0.f);
	// Loads and decodes the sound, so that a later play() starts at once.
	SNK_API bool preload(const entt::registry& world, const res::tag& sound);
}
