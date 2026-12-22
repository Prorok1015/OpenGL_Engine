#pragma once
#include <glm/glm.hpp>

namespace rnd
{
	// The rectangle of a view in a target of size `target`: all of a target as large as the view, the camera's viewport in a
	// larger one, which views share. The window is never "as large as the view": there the viewport is the rectangle (#1688).
	inline glm::ivec4 view_rect_in(glm::ivec2 target, const glm::ivec4& viewport)
	{
		if (target == glm::ivec2{ viewport.z, viewport.w }) {
			return { 0, 0, viewport.z, viewport.w };
		}
		return viewport;
	}
}
