#pragma once
#include <snk/scene/level/scn_world_display.h>
#include <snk/common/snk_api.h>
#include <entt/entity/registry.hpp>
#include <optional>
#include <string>

namespace scn
{
	class context_set;
	class world_context;

	// The camera a world_display shows now: the named one, else the camera with a texture target whose entity has the lowest
	// index, which for a world as it was loaded is the first of its file. The same in the editor as in the game (scn_camera_marks.h).
	struct display_source
	{
		world_context* world = nullptr;
		entt::entity camera = entt::null;
		// Why there is none, or why it may not be the one meant, for Problems. None when all is well: a warm frame makes no
		// string, which allocates even when empty in an MSVC Debug build.
		std::optional<std::string> problem;
	};

	// Looked up anew each time: worlds and cameras come and go. `holder` is the world of `set` that has the display on `entity`.
	SNK_API display_source find_display_source(const context_set& set, const world_context& holder, entt::entity entity, const world_display& display);
}
