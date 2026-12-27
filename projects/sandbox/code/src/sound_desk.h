#pragma once
// The sound level of code (res/levels/sound_desk.desc, #1977): a sound, a music and its volume from the keys of a player.

#include <snk/ecs/ecs_system.h>
#include <snk/game/gs_settings.h>

namespace gs { class module_context; }

namespace sandbox
{
	inline constexpr const char* k_sound_desk_system = "sandbox::sound_desk";

	// Only the code names these sounds: the pack would not have them otherwise.
	void package_sound_desk(gs::module_context& context);

	// `settings` outlives the systems of the module.
	void register_sound_desk_system(ecs::system_factory& systems, gs::game_settings& settings);
}
