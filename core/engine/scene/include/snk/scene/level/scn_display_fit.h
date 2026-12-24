#pragma once
#include <cstdint>

namespace scn
{
	enum class display_fit_mode : std::uint8_t { fixed, resize };

	// How a world_display{screen} of the same entity is sized (UI_SURFACES 6).
	struct display_fit
	{
		// `fixed`: the shown world stays as it is. `resize`: the shown camera takes the pixels of the display, and the
		// world's ui_root, if it has one, their size in UI units.
		display_fit_mode mode = display_fit_mode::fixed;
		// The height of the main view in which one UI unit is one pixel.
		float reference_height = 1080.f;
		float player_scale = 1.f;
		// `resize`: the scale of the window's monitor (150 % in Windows) multiplies the size of a UI unit too.
		bool system_scale = true;

		bool operator==(const display_fit&) const = default;
	};
}
