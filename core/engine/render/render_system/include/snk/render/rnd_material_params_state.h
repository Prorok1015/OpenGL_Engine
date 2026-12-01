#pragma once
#include <cstdint>

namespace rnd
{
	// Whether the materials render_system compiles are drawn over phong_params (#1473): true while its compiler's params_kind
	// is phong (the engine's, or a module's wrapper of it, #1542), false for a module's own compiler. `generation`
	// grows with every set_material_compiler, so a reader sees a change it read before.
	struct material_params_state
	{
		bool phong = true;
		std::uint64_t generation = 0;
	};
}
