#pragma once
#include <snk/application/app_frame_stage.h>
#include <snk/common/snk_api.h>
#include <snk/audio/aud_audio_system.h>
#include <vector>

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
}
