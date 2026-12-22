#pragma once
#include <snk/scene/level/scn_world_display.h>
#include <snk/common/snk_api.h>
#include <entt/entity/registry.hpp>
#include <string>
#include <string_view>

namespace scn
{
	class context_set;
	class world_context;

	// A display of a camera that draws into the window shows nothing. In the editor such a camera draws into a texture of the
	// Game view, so the editor says this itself.
	inline constexpr std::string_view k_display_of_window_camera = "its camera draws into the window, not into a texture: give the camera a color target";

	// The camera a world_display shows now.
	struct display_source
	{
		world_context* world = nullptr;
		entt::entity camera = entt::null;
		// Why there is none, or why it may not be the one meant, for Problems; empty when all is well.
		std::string problem;
	};

	// Looked up anew each time: worlds and cameras come and go. `holder` is the world of `set` that has the display on `entity`.
	SNK_API display_source find_display_source(const context_set& set, const world_context& holder, entt::entity entity, const world_display& display);

	// "display 'monitor/screen' of world '3d'", as Problems names it.
	SNK_API std::string display_name(const world_context& holder, entt::entity entity);
}
