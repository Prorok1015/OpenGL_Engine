#pragma once
#include <snk/driver/rnd_bind_group.h>
#include <snk/render/shader/rnd_material_params.h>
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

	// Set 1, inputs of a pass: textures. The composition reads two, the skybox one, a scene that mirrors its sky the sky's mirror.
	inline constexpr std::uint32_t accum_slot = 0;
	inline constexpr std::uint32_t reveal_slot = 1;
	inline constexpr std::uint32_t sky_slot = 0;

	// Set 2, material: the MaterialParams and MaterialUv blocks and the maps of the material shaders (SNK_TEX(2, n)).
	inline constexpr std::uint32_t material_params_slot = 0;
	inline constexpr std::uint32_t material_uv_slot = 1;
	inline constexpr std::uint32_t diffuse_slot = 0;
	inline constexpr std::uint32_t specular_slot = 1;
	inline constexpr std::uint32_t normal_slot = 2;
	// Of a metal/rough material (#2044): roughness in G and metalness in B, emissive, occlusion in R.
	inline constexpr std::uint32_t metallic_roughness_slot = 3;
	inline constexpr std::uint32_t emissive_slot = 4;
	inline constexpr std::uint32_t occlusion_slot = 5;
	inline constexpr std::uint32_t material_texture_count = 6;

	// Set 3, object: one uniform block moved per draw by a dynamic offset, and two storage buffers.
	inline constexpr std::uint32_t object_slot = 0;
	inline constexpr std::uint32_t bones_slot = 0;
	inline constexpr std::uint32_t skin_slot = 1;
}

namespace rnd
{
	// The values one draw takes over its material's (#1473, EPIC-83 section 17): `values` are the first bytes of the
	// MaterialParams block of the material's shader, at the block's own offsets; a member counts where `mask` has its bit
	// (object_param_place_of).
	struct object_params
	{
		std::uint32_t mask = 0;
		glm::vec4 values[object_param_vectors]{};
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
		// Matrices of the object's skeleton from bone_offset: a weight past them reads none. 0 names no number, and nothing
		// is checked: what a module built before the field leaves (#2237).
		std::uint32_t bone_count = 0;
		std::uint32_t pad0 = 0;
		glm::vec4 params[object_param_vectors]{};
		// The draw's own values (per_draw_params); the defaults change nothing.
		glm::vec4 uv_rect = whole_uv_rect;
		glm::vec4 tint{ 1.0f };
		glm::vec4 slice{ 0.0f };
		glm::vec4 slice_uv{ 0.0f };
	};

	static_assert(offsetof(object_data, world) == 0);
	static_assert(offsetof(object_data, bone_offset) == 64);
	static_assert(offsetof(object_data, param_mask) == 68);
	static_assert(offsetof(object_data, bone_count) == 72);
	static_assert(offsetof(object_data, params) == 80);
	static_assert(offsetof(object_data, uv_rect) == 192);
	static_assert(offsetof(object_data, tint) == 208);
	static_assert(offsetof(object_data, slice) == 224);
	static_assert(offsetof(object_data, slice_uv) == 240);
	// The stride of the ring at the uniform offset alignments of 64 and 256 already: a byte more doubles it there.
	static_assert(sizeof(object_data) == 256);

	// std140 block MaterialUv of per_draw_lib.glsl: which part of its texture each slot of set 2 reads.
	struct material_uv
	{
		glm::vec4 rects[bindings::material_texture_count]{ whole_uv_rect, whole_uv_rect, whole_uv_rect, whole_uv_rect, whole_uv_rect, whole_uv_rect };
	};

	static_assert(bindings::material_texture_count == 6, "samplerUvRects of per_draw_lib.glsl has a rect a slot: change both");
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

	// Set 1 of the skybox pass and of a scene that mirrors its sky: the cubemap.
	inline driver::bind_group_layout_desc sky_layout_desc()
	{
		driver::bind_group_layout_desc desc;
		desc.entries.push_back({ driver::binding_type::texture, bindings::sky_slot, driver::shader_stage::fragment, false });
		return desc;
	}

	// Set 2: MaterialParams, the maps by slot and MaterialUv. A map the material does not have is a placeholder texture.
	inline driver::bind_group_layout_desc material_layout_desc()
	{
		driver::bind_group_layout_desc desc;
		desc.entries.push_back({ driver::binding_type::ubo, bindings::material_params_slot, driver::shader_stage::fragment, false });
		for (std::uint32_t slot = 0; slot < bindings::material_texture_count; ++slot) {
			desc.entries.push_back({ driver::binding_type::texture, slot, driver::shader_stage::fragment, false });
		}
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
		// The same with the mirror of the view's sky in set 1; bound only where a sky reflects.
		list scene_with_sky() const { return { frame, sky, material, object }; }
		// The debug lines read the camera only.
		list frame_only() const { return { frame }; }
		list skybox() const { return { frame, sky }; }
		list composite() const { return { {}, composition }; }
	};
}
