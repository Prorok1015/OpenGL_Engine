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
// The calls return false (play: an empty id) where nothing sounds: in Edit, in a preview and for a world of no set. A set takes 256
// play(), play_music() and preload() calls and 1024 stop() and stop_music() calls a frame; more are dropped, and the result does not show it. The log says each
// of these once.
namespace aud
{
	// A sound play() started, within its set of worlds. Empty: none. The editor keeps the numbers across a reload of the module in
	// Play. Do not write one into a saved game: the next run counts from 1 again, and the number names another sound.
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
	// Also a sound that has not started yet. True for one that has ended already. A pause of the game cuts the fade short.
	SNK_API bool stop(const entt::registry& world, voice_id voice, float fade_seconds = 0.f);
	// The music of the set: one at a time (EPIC-75 section 7, #1973). It goes on over a change of the level and over a reload of the
	// module in the editor's Play, follows the player's music volume whatever the category of the sound, and is not stopped by a
	// time scale of 0, nor while a game waits for the first picture of its next level. `sound` that plays already, or is about to: nothing. Else the music that plays goes on until the new one is
	// loaded, then one fades out while the other fades in; when the new one cannot be loaded, the old one stays. That holds after a
	// stop_music() in the same frame too, unless both name one sound: it starts from the beginning.
	// A fade takes 60 seconds at most. In a pause both calls wait for its end, and only then does the new music begin to load:
	// preload() it to have it at once.
	SNK_API bool play_music(const entt::registry& world, const res::tag& sound, float fade_seconds = 1.f);
	SNK_API bool stop_music(const entt::registry& world, float fade_seconds = 1.f);
	// Loads and decodes the sound, so that a later play() starts at once.
	SNK_API bool preload(const entt::registry& world, const res::tag& sound);
}
