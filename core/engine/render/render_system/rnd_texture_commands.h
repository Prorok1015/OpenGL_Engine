#pragma once
#include <snk/command/cmd_registry.h>

namespace rnd
{
	class texture_manager;

	// Registers `render.textures{count?}` -> `{bytes, budget_bytes, slots, filled, largest: [{tag, bytes, width, height}]}`: the
	// estimated video memory of the textures (EPIC-65 #1606), the `count` largest (default 20). `textures` must outlive it.
	[[nodiscard]] cmd::registration register_texture_commands(cmd::command_registry& registry, const texture_manager& textures);
}
