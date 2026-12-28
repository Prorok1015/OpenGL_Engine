#pragma once
#include <array>
#include <string_view>

// Every engine resource an imported desc may name. The editor accepts no other from the decoder process (#2188): a new
// one goes into k_all too.
namespace mdl::reference {

	inline constexpr std::string_view base_geometry = "res://base_geometry.desc";
	inline constexpr std::string_view base_material = "res://base_material.desc";
	inline constexpr std::string_view base_texture = "res://base_texture.desc";
	inline constexpr std::string_view phong_shader = "res://shaders/mix_opaque_trans_scene.shader.desc";
	inline constexpr std::string_view pbr_shader = "res://shaders/pbr.shader.desc";
	inline constexpr std::string_view pbr_blend_shader = "res://shaders/pbr_mix.shader.desc";

	inline constexpr std::array k_parents{ base_geometry, base_material, base_texture };
	inline constexpr std::array k_all{ base_geometry, base_material, base_texture, phong_shader, pbr_shader, pbr_blend_shader };

}
