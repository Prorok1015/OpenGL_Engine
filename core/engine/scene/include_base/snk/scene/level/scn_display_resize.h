#pragma once
#include <snk/common/snk_api.h>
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

	// A UI unit grows with the height of the window already, so the scale of a dense monitor would count twice: with this
	// limit a layout made for 1080 units never gets less than 720 because of it (UI_SURFACES 6).
	inline constexpr float k_max_monitor_ui_scale = 1.5f;

	// What context_manager::set_system_ui_scale takes: `configured` (ui/system_scale) as it is when it is above zero, else the
	// scale of the window's monitor up to k_max_monitor_ui_scale; 1 for a monitor that gives no scale.
	SNK_API float system_ui_scale(float configured, float monitor);

	// The pixels of one UI unit for a display with `fit` (null: none) in a main view this high. A value that is not above
	// zero is taken as the default. `system_scale`: context_set::system_ui_scale(), for a display{resize} that wants it.
	float display_scale(const display_fit* fit, float frame_height, float system_scale);

	// Sizes the cameras and layouts that the screen displays{resize} show, by the main views of the previous frame; runs
	// before the worlds update. Writes a component only when its value changes.
	void resize_displays(context_manager& contexts, const glm::ivec2& backbuffer_size);
}
