#pragma once

// Marks a host with a picture of its own (the editor) puts on the cameras of a world, for whoever asks which cameras the game
// has (#1624). Neither is saved: the host registers them in its catalog and puts them back.
namespace scn
{
	// A camera of the host's own (the Scene View): no camera of the world.
	struct tool_camera {};

	// Draws into the window in the game; the host gave it a texture in place of the window.
	struct window_camera {};
}
