#pragma once

// Lives in the scene's headers, not the game's: the engine's event types are registered by scn::register_engine_event_types,
// before the game layer exists, and the scene cannot include the game.
namespace gs {
	// A setting of a game module changed its value (#1170): posted once per frame, on the main thread, to every world of
	// the module's layer. `name` is the setting's name without the "game/" prefix (a setting's name is at most 80 bytes).
	struct setting_changed {
		char name[96] = {};
	};
}
