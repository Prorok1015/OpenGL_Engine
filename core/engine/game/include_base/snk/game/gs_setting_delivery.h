#pragma once
#include <snk/common/snk_api.h>

namespace scn {
	class context_manager;
	class scene_layer;
}

// Base only (include_base/, not installed in the SDK).
//
// The change signal of the game settings (#1170): the settings of a module's layer are bound to it, and once a frame, before
// the worlds update, every setting that changed is posted as gs::setting_changed to every world of that layer.
namespace gs {
	class game_settings;

	SNK_API void bind_settings_to_layer(game_settings& settings, const scn::scene_layer& layer);
	// Before the settings are destroyed.
	SNK_API void unbind_settings(game_settings& settings);
	// Main thread, outside the update of the contexts. Worlds made after the change do not hear it (generation() tells them).
	SNK_API void deliver_setting_changes(scn::context_manager& contexts);
}
