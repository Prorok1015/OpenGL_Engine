#pragma once
#include <snk/audio/aud_audio_system.h>
#include <snk/common/snk_api.h>
#include <cstdint>

// Base only (include_base/, not installed in the SDK).
namespace gs
{
	class game_settings;
	class game_settings_registry;

	// What the player chose for the sound (EPIC-75 section 10, #1975): audio/master, audio/music, audio/sfx, audio/ui, audio/voice and
	// audio/mute_in_background among the settings of the loaded game module. Main thread.
	class SNK_API audio_settings
	{
	public:
		// Once the module has declared its own. A name it declared stays its own: a volume may be any number with a range, whose ends
		// are silence and full volume. One of another kind is warned about and not read.
		static void declare(game_settings& settings);

		// Reads the settings of the loaded module when they changed. Without a module the last values stay: music goes on over a
		// reload of the module and must not get louder meanwhile.
		void update(const game_settings_registry& registry);

		const aud::player_volumes& volumes() const { return m_volumes; }
		bool mutes_in_background() const { return m_mutes_in_background; }

	private:
		void read(const game_settings& settings);

		aud::player_volumes m_volumes;
		bool m_mutes_in_background = true;
		// Asked for again once the revision of the registry moves.
		const game_settings* m_settings = nullptr;
		std::uint64_t m_revision = 0;
		std::uint64_t m_generation = 0;
	};
}
