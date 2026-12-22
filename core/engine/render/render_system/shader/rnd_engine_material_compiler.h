#pragma once

namespace rnd
{
	struct material_compiler_interface;

	// Whether `compiler` is the engine's own, so a config it gives is the shader desc's (#1620). A module's compiler, a
	// wrapper of the engine's included, may give another program: the desc's pass modes say nothing about that one.
	bool is_engine_material_compiler(const material_compiler_interface& compiler) noexcept;
}
