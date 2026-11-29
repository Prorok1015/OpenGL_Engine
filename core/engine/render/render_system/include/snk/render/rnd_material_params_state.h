#pragma once
#include <cstdint>

namespace rnd
{
	// Whether the materials render_system compiles are drawn over phong_params (#1473): true while the engine's
	// default_material_compiler makes them, false once a module's compiler does (set_material_compiler). `generation`
	// grows with every set_material_compiler, so a reader sees a change it read before.
	struct material_params_state
	{
		bool phong = true;
		std::uint64_t generation = 0;
	};
}
