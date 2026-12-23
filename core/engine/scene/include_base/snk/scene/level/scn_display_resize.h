#pragma once
#include <glm/glm.hpp>
#include <string>
#include <vector>

namespace scn
{
	class context_manager;
	struct display_fit;

	// World ctx of a display's world: why its displays are not sized as written. The extractor shows them with the view rows.
	struct display_fit_problems
	{
		std::vector<std::string> rows;
	};

	// The pixels of one UI unit for a display with `fit` (null: none) in a main view this high. A value that is not above
	// zero is taken as the default.
	float display_scale(const display_fit* fit, float frame_height);

	// Sizes the cameras and layouts that the screen displays{resize} show, by the main views of the previous frame; runs
	// before the worlds update. Writes a component only when its value changes.
	void resize_displays(context_manager& contexts, const glm::ivec2& backbuffer_size);
}
