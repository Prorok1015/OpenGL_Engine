#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <snk/common/snk_api.h>
#include <snk/desc/desc_schema_ops.h>
#include <snk/scene/scn_timeline_desc.h>

// Which fields of a component a timeline track may write (#1991): the rule of a bind, shared with whoever offers fields
// to animate. The "transform" and "material" pseudo-components have rules of their own.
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

	// What a number or bool track writes at its offset.
	constexpr std::size_t timeline_field_bytes(timeline_value_type type) noexcept
	{
		return type == timeline_value_type::bool_ ? sizeof(bool) : stride_of(type) * sizeof(float);
	}
}
