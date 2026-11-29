#pragma once
#include "edt_document_toolbar_model.h"
#include <optional>

namespace gui { struct theme_semantic_colors; }

namespace edt
{
	// Draws the top toolbar of an editor window (EPIC-82 section 7, #1404) in one row: the default button in the
	// theme's `info` shades, a button that is off with its reason as a tooltip. Returns the button pressed this frame.
	std::optional<toolbar_button_id> draw_document_toolbar(const toolbar_state& state,
		const gui::theme_semantic_colors& colors);
}
