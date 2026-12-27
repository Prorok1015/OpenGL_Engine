#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
#include <snk/common/snk_api.h>
#include <snk/desc/desc_schema_ops.h>
#include <snk/scene/scn_timeline_desc.h>
#include <entt/fwd.hpp>

// Which fields of a component a timeline track may write (#1991): the rule of a bind, shared with whoever offers fields
// to animate. The "transform" and "material" pseudo-components have rules of their own, given here as what a bind reads.
// Base-only (include_base): the editor calls it, never a game module.
namespace scn
{
	class component_catalog;
	struct component_entry;

	struct timeline_field
	{
		// Why no track may write it; empty: it may.
		std::string reason;
		// The part of the track at fault: "/component", "/path" or "/type".
		std::string_view at;
		const component_entry* entry = nullptr;
		// A component without a C++ type, whose value lives in a blob.
		bool blob = false;
		desc::field_kind kind = desc::field_kind::custom;
		// Float, vector, color, quat and bool tracks: where the value lies in the component.
		std::uint32_t offset = desc::k_not_animatable;
		// Enum and tag tracks: the field's ops and where the structure holding it starts.
		const desc::field_ops* leaf = nullptr;
		std::uint32_t parent_offset = desc::k_not_animatable;
	};

	// `has_descs`: a desc_system is at hand, which a track of a desc reference needs.
	SNK_API timeline_field check_timeline_field(const component_catalog* catalog, std::string_view component, std::string_view path,
		timeline_value_type type, bool has_descs);

	// Enum and tag tracks write through component_entry::patch_field.
	constexpr bool is_written_through_entry(timeline_value_type type) noexcept
	{
		return type == timeline_value_type::enum_ || type == timeline_value_type::tag;
	}

	// What a "transform" track of `channel` (scn::k_trs_*) reads off the node now: x, y, z, w of a rotation, else x, y, z.
	SNK_API std::array<float, 4> timeline_channel_now(const entt::registry& reg, entt::entity entity, std::uint8_t channel);

	// A parameter of the object's material a "material" track may write.
	struct timeline_material_param
	{
		std::string name;
		timeline_value_type type = timeline_value_type::float_;
	};

	// The parameters the shader of the object's material declares (phong's for one that declares none) and an object can set
	// for itself, in the shader's order. Empty without a material, or while it or its shader is not loaded.
	SNK_API std::vector<timeline_material_param> timeline_material_params(const entt::registry& reg, entt::entity entity);

	// Why a "material" track of `path` and `type` can write no material, whatever its shader declares; empty when it can.
	SNK_API std::string material_track_problem(std::string_view path, timeline_value_type type);

	// What the object draws the material parameter `name` with now: what a "material" track of it starts from.
	SNK_API std::array<float, 4> timeline_material_now(const entt::registry& reg, entt::entity entity, std::string_view name);

	// What a number or bool track writes at its offset.
	constexpr std::size_t timeline_field_bytes(timeline_value_type type) noexcept
	{
		return type == timeline_value_type::bool_ ? sizeof(bool) : stride_of(type) * sizeof(float);
	}
}
