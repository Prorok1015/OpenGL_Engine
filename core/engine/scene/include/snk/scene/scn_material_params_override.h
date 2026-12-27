#pragma once
#include <cstdint>
#include <memory>
#include <optional>
#include <string_view>
#include <glm/vec4.hpp>
#include <snk/common/snk_api.h>
#include <snk/render/rnd_material_params_state.h>
#include <snk/render/shader/rnd_material_params.h>

namespace rnd { class shader_object_params; }

namespace scn
{
	// What the timeline tracks of the pseudo-component "material" wrote for one object (#1473, EPIC-83 section 17): the
	// material parameters whose bit is in `mask` are drawn with `values` instead of the material's, for this object alone;
	// its material, shared with other objects, does not change. A parameter lies where `block` has it
	// (rnd::object_param_place_of): the MaterialParams block of the material's shader when it was written, or, before the
	// material loaded, a block of the parameters written. A material with another block draws them by name. Derived: never saved, so the level and the material file keep their authored values (#1479).
	// It wins over any material, an instance material (#1403) too: what the runtime animates is drawn over what was authored.
	struct material_params_override
	{
		std::shared_ptr<const rnd::material_block> block;
		std::uint32_t mask = 0;
		glm::vec4 values[rnd::object_param_vectors]{};
	};

	inline constexpr std::string_view material_pseudo_component = "material";
	inline constexpr std::string_view material_params_override_name = "scn.material_params_override";

	// The parameter a "material" track's path names: "/uniforms/<name>". nullopt for any other path. Whether the object's
	// material has it is its shader's to say.
	SNK_API std::optional<std::string_view> material_param_of(std::string_view path);

	// In a world's ctx from its creation (context_set): the render system's material_params_state, which
	// set_material_compiler changes. An object's own parameters are drawn only over phong_params in v1, so a "material"
	// track of a world whose materials a module's compiler makes is a bind error, and a change of the compiler binds the
	// timelines again. Per compiler (its params_kind, #1542), not per shader: a module's own compiler that keeps the engine's
	// shaders is refused too unless it says phong; a material whose shader does not read the value warns (#1556). A world without it has the engine's compiler.
	struct material_params_layout
	{
		const rnd::material_params_state* state = nullptr;
		// What the built shader programs read of an object's parameters (#1556): a material whose shader reads none of a
		// track's parameter warns. Null: nothing known, no warning.
		const rnd::shader_object_params* object_reads = nullptr;
	};
}
