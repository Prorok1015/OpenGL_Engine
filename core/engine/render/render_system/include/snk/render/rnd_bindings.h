#pragma once
#include <snk/driver/rnd_bind_group.h>
#include <snk/render/texture/rnd_texture_id.h>

#include <cstddef>
#include <cstdint>
#include <glm/mat4x4.hpp>
#include <glm/vec4.hpp>

// What the engine's shaders read from bind groups. The numbers are the (set, slot) of SNK_UBO/SNK_SSBO/SNK_TEX in
// core/res/shaders/snk_common.glsl and the shaders that include it; the backend's binding table turns them into
// the numbers of its API.
namespace rnd::bindings
{
	// Set 0, frame and view: uniform blocks.
	inline constexpr std::uint32_t matrices_slot = 0;
	inline constexpr std::uint32_t lights_slot = 1;
	inline constexpr std::uint32_t shadow_slot = 2;
	// Set 0: textures.
	inline constexpr std::uint32_t shadow_map_slot = 0;

	// Set 1, inputs of a pass: textures. The composition reads two, the skybox one.
	inline constexpr std::uint32_t accum_slot = 0;
	inline constexpr std::uint32_t reveal_slot = 1;
	inline constexpr std::uint32_t sky_slot = 0;

	// Set 2, material: the MaterialParams and MaterialUv blocks and the maps of the phong shaders (SNK_TEX(2, n)).
	inline constexpr std::uint32_t material_params_slot = 0;
	inline constexpr std::uint32_t material_uv_slot = 1;
	inline constexpr std::uint32_t diffuse_slot = 0;
	inline constexpr std::uint32_t specular_slot = 1;
	inline constexpr std::uint32_t normal_slot = 2;
	inline constexpr std::uint32_t material_texture_count = 3;

	// Set 3, object: one uniform block moved per draw by a dynamic offset, and two storage buffers.
	inline constexpr std::uint32_t object_slot = 0;
	inline constexpr std::uint32_t bones_slot = 0;
	inline constexpr std::uint32_t skin_slot = 1;
}

namespace rnd
{
	// The material parameters one object may set for itself (#1473, EPIC-83 section 7): the slots of object_data::params,
	// each a vec4 (a float parameter in .x), and the bits of object_data::param_mask. The fixed list of phong_params.
	namespace object_param
	{
		inline constexpr std::uint32_t albedo = 0;
		inline constexpr std::uint32_t emissive = 1;
		inline constexpr std::uint32_t shininess = 2;
		inline constexpr std::uint32_t alpha_cutoff = 3;
		inline constexpr std::uint32_t count = 4;
	}

	// The values one draw takes over its material's: those whose bit (1 << object_param) is in `mask`.
	struct object_params
	{
		std::uint32_t mask = 0;
		glm::vec4 values[object_param::count]{};
	};

	// std140 block Shadows of phong_model_lib.frag.
	struct shadow_params
	{
		// From the world relative to the camera to the clip space of the light the map was drawn with.
		glm::mat4 matrix{ 1.0f };
		// x: the side of the map in texels, y: the depth bias, z: the index of the light, w: 1 while there is a map.
		glm::vec4 values{ 0.0f };
	};

	static_assert(offsetof(shadow_params, values) == 64);
	static_assert(sizeof(shadow_params) == 80);

	// std140 block ObjectData of snk_common.glsl. A shader reads `params` only where `param_mask` has the bit.
	struct object_data
	{
		glm::mat4 world{ 1.0f };
		std::uint32_t bone_offset = 0;
		std::uint32_t param_mask = 0;
		std::uint32_t pad0[2]{};
		glm::vec4 params[object_param::count]{};
		// The draw's own values (per_draw_params); the defaults change nothing.
		glm::vec4 uv_rect = whole_uv_rect;
		glm::vec4 tint{ 1.0f };
		glm::vec4 slice{ 0.0f };
		glm::vec4 slice_uv{ 0.0f };
	};

	static_assert(offsetof(object_data, world) == 0);
	static_assert(offsetof(object_data, bone_offset) == 64);
	static_assert(offsetof(object_data, param_mask) == 68);
	static_assert(offsetof(object_data, params) == 80);
	static_assert(offsetof(object_data, uv_rect) == 144);
	static_assert(offsetof(object_data, tint) == 160);
	static_assert(offsetof(object_data, slice) == 176);
	static_assert(offsetof(object_data, slice_uv) == 192);
	static_assert(sizeof(object_data) == 208);

	// std140 block MaterialUv of per_draw_lib.glsl: which part of its texture each slot of set 2 reads.
	struct material_uv
	{
		glm::vec4 rects[bindings::material_texture_count]{ whole_uv_rect, whole_uv_rect, whole_uv_rect };
	};

	static_assert(bindings::material_texture_count == 3, "samplerUvRects of per_draw_lib.glsl has a rect a slot: change both");
	static_assert(sizeof(material_uv) == 16 * bindings::material_texture_count);

	// Set 0: Matrices and GlobalLights, read by vertex and fragment stages.
	inline driver::bind_group_layout_desc frame_layout_desc()
	{
		driver::bind_group_layout_desc desc;
		desc.entries.push_back({ driver::binding_type::ubo, bindings::matrices_slot, driver::shader_stage::all, false });
		desc.entries.push_back({ driver::binding_type::ubo, bindings::lights_slot, driver::shader_stage::all, false });
		desc.entries.push_back({ driver::binding_type::ubo, bindings::shadow_slot, driver::shader_stage::fragment, false });
		desc.entries.push_back({ driver::binding_type::texture, bindings::shadow_map_slot, driver::shader_stage::fragment, false });
		return desc;
	}

	// Set 1 of the composition pass: the transparent accumulation and revealage targets.
	inline driver::bind_group_layout_desc composition_layout_desc()
	{
		driver::bind_group_layout_desc desc;
		desc.entries.push_back({ driver::binding_type::texture, bindings::accum_slot, driver::shader_stage::fragment, false });
		desc.entries.push_back({ driver::binding_type::texture, bindings::reveal_slot, driver::shader_stage::fragment, false });
		return desc;
	}

	// Set 1 of the skybox pass: the cubemap.
	inline driver::bind_group_layout_desc sky_layout_desc()
	{
		driver::bind_group_layout_desc desc;
		desc.entries.push_back({ driver::binding_type::texture, bindings::sky_slot, driver::shader_stage::fragment, false });
		return desc;
	}

	// Set 2: MaterialParams, the three maps and MaterialUv. A map the material does not have is a placeholder texture.
	inline driver::bind_group_layout_desc material_layout_desc()
	{
		driver::bind_group_layout_desc desc;
		desc.entries.push_back({ driver::binding_type::ubo, bindings::material_params_slot, driver::shader_stage::fragment, false });
		desc.entries.push_back({ driver::binding_type::texture, bindings::diffuse_slot, driver::shader_stage::fragment, false });
		desc.entries.push_back({ driver::binding_type::texture, bindings::specular_slot, driver::shader_stage::fragment, false });
		desc.entries.push_back({ driver::binding_type::texture, bindings::normal_slot, driver::shader_stage::fragment, false });
		desc.entries.push_back({ driver::binding_type::ubo, bindings::material_uv_slot, driver::shader_stage::fragment, false });
		return desc;
	}

	// Set 3: ObjectData (the offset of the draw's element is dynamic), the frame's bone matrices and the skin's index buffer.
	inline driver::bind_group_layout_desc object_layout_desc()
	{
		driver::bind_group_layout_desc desc;
		desc.entries.push_back({ driver::binding_type::ubo, bindings::object_slot, driver::shader_stage::vertex | driver::shader_stage::fragment, true });
		desc.entries.push_back({ driver::binding_type::ssbo, bindings::bones_slot, driver::shader_stage::vertex, false });
		desc.entries.push_back({ driver::binding_type::ssbo, bindings::skin_slot, driver::shader_stage::vertex, false });
		return desc;
	}
}

namespace rnd
{
	// The bind group layouts of the engine's sets, made once. A pass names the ones its shaders read in the
	// pipelines it builds (pipeline_desc::set_layouts), which is what the validation checks a draw against.
	struct set_layouts
	{
		driver::bind_group_layout_handle frame;
		driver::bind_group_layout_handle composition;
		driver::bind_group_layout_handle sky;
		driver::bind_group_layout_handle material;
		driver::bind_group_layout_handle object;

		using list = ds::fixed_vector<driver::bind_group_layout_handle, driver::max_bind_sets>;

		// Shaders of the scene: set 0, the material of set 2 and the per-draw set 3.
		list scene() const { return { frame, {}, material, object }; }
		// The debug lines read the camera only.
		list frame_only() const { return { frame }; }
		list skybox() const { return { frame, sky }; }
		list composite() const { return { {}, composition }; }
	};
}
