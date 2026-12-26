#pragma once
#include <snk/application/app_frame_stage.h>
#include <snk/common/snk_api.h>
#include <snk/audio/aud_audio_system.h>
#include <string_view>
#include <vector>

namespace app { struct deterministic_time; }
namespace ds { class app_data_storage; }
namespace scn { class context_manager; }

namespace gs
{
	// Hands every set of worlds that is not edited to the sound (EPIC-75 section 8, #1972): its state, what its worlds asked for
	// and their audio_source components. After the frame's update; `seconds` is the time of the frame, not of the worlds.
	class SNK_API audio_frame
	{
	public:
		// Null `audio`: what the worlds asked for is dropped.
		void run(scn::context_manager& contexts, aud::audio_system* audio, float seconds);

	private:
		std::vector<aud::world_sound_state> m_worlds;
		std::vector<aud::sound_command> m_dropped;
	};

	// The stage "audio", right after `update`. A storage without an aud::audio_system: every command is dropped.
	SNK_API void register_audio_frame_stage(app::frame_stage_registry& registry);

	// `backend`: audio/backend. Without a window or in deterministic time nobody listens, whatever it says (EPIC-75 section 5).
	SNK_API bool opens_sound_device(std::string_view backend, bool has_window, const app::deterministic_time& time);
	// Gives the audio_system of the storage its output. Needs the window system and app::deterministic_time.
	SNK_API void choose_sound_output(ds::app_data_storage& data);

	// The stage "mute_in_background", before `update`: no sound while the window of the game has no focus, unless
	// audio/mute_in_background is off (EPIC-75 section 10). Of a game only: the editor goes on playing beside another program.
	SNK_API void register_mute_in_background_stage(app::frame_stage_registry& registry);
}
