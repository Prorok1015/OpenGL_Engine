#pragma once
#include <snk/common/snk_api.h>
#include <entt/entity/registry.hpp>
#include <glm/glm.hpp>

namespace scn
{
	class context_set;
	class world_context;

	// Whether the camera draws a layer of the window's picture, here or in the game; the entity must have a camera_component.
	SNK_API bool is_window_camera(const entt::registry& reg, entt::entity camera);

	struct camera_view
	{
		entt::entity camera = entt::null;
		glm::ivec4 viewport{ 0 };
		int layer = 0;
	};

	// The window's camera of the lowest layer that has a viewport (`backbuffer_size` stands in for a missing one of a backbuffer
	// camera), the lowest entity index of equal layers; a null camera when there is none.
	SNK_API camera_view find_window_view(const entt::registry& reg, const glm::ivec2& backbuffer_size);
	// The same among all the cameras, those of a texture and of the host too.
	SNK_API camera_view find_any_view(const entt::registry& reg, const glm::ivec2& backbuffer_size);

	// The view the screen displays of a set are laid out by (EPIC-85 section 3.1): the find_window_view of the lowest layer among
	// the worlds of the set that are extracted, the first world of equal ones; a null world when there is none.
	struct main_view
	{
		world_context* world = nullptr;
		camera_view view;
	};
	SNK_API main_view find_main_view(context_set& set, const glm::ivec2& backbuffer_size);

	// Whether an extracted world of the set has a camera of the window, with a viewport or not.
	SNK_API bool has_window_camera(const context_set& set);
}
