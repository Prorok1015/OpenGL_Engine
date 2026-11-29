#pragma once
#include <cstdint>
#include <optional>
#include <string_view>
#include <glm/vec4.hpp>
#include <snk/common/snk_api.h>
#include <snk/scene/scn_timeline_desc.h>

namespace scn
{
	// What the timeline tracks of the pseudo-component "material" wrote for one object (#1473, EPIC-83 section 7): the
	// material parameters whose bit (1 << slot) is in `mask` are drawn with `values` instead of the material's, for this
	// object alone; its material, shared with other objects, does not change. Slots and their order are
	// rnd::object_param (rnd_bindings.h); a float parameter is in .x. Derived: never saved, so the level and the material
	// file keep their authored values (#1479). It wins over any material, an instance material (#1403) too: what the
	// runtime animates is drawn over what was authored.
	struct material_params_override
	{
		std::uint32_t mask = 0;
		glm::vec4 values[4]{};
	};

	inline constexpr std::string_view material_pseudo_component = "material";

	// The slot of a "material" track's path and the value type it takes.
	struct material_param_slot
	{
		std::uint32_t slot = 0;
		timeline_value_type type = timeline_value_type::float_;
	};

	// "/uniforms/albedo" and "/uniforms/emissive" (color or vec4), "/uniforms/shininess" and "/uniforms/alpha_cutoff"
	// (float): the keys of material_desc's fixed parameters. nullopt for any other path.
	SNK_API std::optional<material_param_slot> material_param_of(std::string_view path);

	// Whether the material parameters of the world's draws are the engine's phong_params, the only layout an object's
	// parameters are drawn with in v1: false when a module's material compiler makes the materials. Set by the render
	// extractor every frame; a world without it has the engine's compiler.
	struct material_params_layout
	{
		bool phong = true;
	};
}
