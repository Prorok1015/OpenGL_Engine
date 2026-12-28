#pragma once
#include <string>
#include <string_view>

namespace edt
{
	// The words a person sees for a component type: "particle_emitter_desc" is "Particle emitter", a module's
	// "game.spin_desc" is "Spin". Derived, not declared by the type: desc::type_schema is part of the module ABI.
	// Files, commands and Problems keep the type name.
	std::string component_display_name(std::string_view type);

	// Whether a search of the Add Component menu finds `type`: by its words or by its type name, whatever the case of
	// ASCII letters.
	bool component_matches(std::string_view type, std::string_view search);
}
