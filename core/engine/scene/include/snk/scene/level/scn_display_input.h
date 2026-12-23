#pragma once
#include <cstdint>

namespace scn
{
	enum class display_input_mode : std::uint8_t { pointer, none };

	// How the world that a world_display of the same entity shows is to get input (UI_SURFACES 4.3). Nothing reads it yet.
	struct display_input
	{
		// `pointer`: the cursor over the display; `none`: it only shows.
		display_input_mode mode = display_input_mode::pointer;
		// While the display is shown, nothing below it in the set gets input.
		bool modal_to_world = false;

		bool operator==(const display_input&) const = default;
	};
}
