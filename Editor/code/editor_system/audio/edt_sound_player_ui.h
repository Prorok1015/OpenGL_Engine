#pragma once
#include "edt_sound_preview.h"
#include <string>
#include <string_view>

namespace gui { struct theme_semantic_colors; }

namespace edt
{
	class ui_probe;

	// Play or Stop, the position in the file, and what went wrong. True: the button was pressed. `refusal`: why Play is off; empty: it is on.
	// `place`: the button's name for the headless smoke (area "sound_player"); a null `probe`: nothing is reported.
	bool draw_sound_player(const sound_preview::status& now, const std::string& refusal, const gui::theme_semantic_colors& colors,
		ui_probe* probe, std::string_view place);
}
