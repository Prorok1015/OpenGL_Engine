#pragma once
#include <snk/command/cmd_registry.h>
#include <snk/editor/edt_registration.h>

#include <vector>

namespace ds
{
	class app_data_storage;
}

namespace edt
{
	// text.measure (read, EPIC-68 section 4.10, #1658): the size of a text before it is drawn, from scn::measure_text over the engine's text
	// services: how wide and high it lays out with a font, a size and a box, how many lines, whether it was cut. For an agent that checks a
	// layout without a picture; it changes nothing and reads no file but the fonts. `services` outlives the registration (the editor's storage).
	void register_text_commands(cmd::command_registry& commands, const ds::app_data_storage& services, std::vector<registration>& out);
}
