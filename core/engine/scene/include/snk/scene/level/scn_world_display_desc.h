#pragma once
#include <snk/desc/desc_hints.hpp>
#include <snk/desc/desc_schema_desc.h>
#include <snk/scene/level/scn_world_display.h>
#include <snk/common/snk_api.h>

#include <boost/describe.hpp>
#include <entt/fwd.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace scn {
	BOOST_DESCRIBE_ENUM(display_output, object, screen)
	BOOST_DESCRIBE_STRUCT(display_anchors, (), (min, max, offset_min, offset_max))

	// world_display::camera in the data: node ids as in "__id".
	struct display_camera_path
	{
		std::vector<std::uint64_t> ids;

		bool operator==(const display_camera_path&) const = default;
	};

	class world_display_desc;
}

// Declared before the class so that the serializer generated for schema_desc sees the attributes.
namespace desc {
	template<>
	struct enum_names<scn::display_output> {
		static constexpr std::string_view name = "display_output";
	};

	// A list of 16-digit hex strings: most ids are above 2^53, which external tools do not keep as a number. Any other
	// element, or a value that is no list, reads as invalid_node_id with a warning.
	template<>
	struct SNK_API json_codec<scn::display_camera_path>
	{
		static json::value to_json(const scn::display_camera_path& path);
		static bool from_json(scn::display_camera_path& path, const json::value& in, const read_context& ctx);
	};

	template<>
	inline constexpr auto field_attrs<scn::display_anchors> = attrs(
		f("min").tooltip("Top-left anchor as a fraction of the main view (0..1)"),
		f("max").tooltip("Bottom-right anchor as a fraction of the main view (0..1)"),
		f("offset_min").tooltip("UI units added to the top-left anchor, y down"),
		f("offset_max").tooltip("UI units added to the bottom-right anchor, y down"));

	template<>
	inline constexpr auto field_attrs<scn::world_display_desc> = attrs(
		f("world").write_if_not_default().tooltip("Name of the shown world in the same set; empty: the embedded world of this node"),
		f("camera").write_if_valid().tooltip("Node ids (16 hex digits, as \"__id\") from the root of that world to its camera; empty: its first camera with a texture target"),
		f("output").write_if_not_default().tooltip("object: on the mesh of this node; screen: over the window's main view. No effect yet"),
		f("z").write_if_not_default().tooltip("screen: a higher one lies over a lower one. No effect yet"),
		f("anchors").ref("display_anchors").tooltip("screen: where it is; none: the whole main view. No effect yet"),
		f("uv_rect").tooltip("The part of the texture shown, {offset x, y, scale x, y} from its bottom left; none: the viewport of the camera. No effect yet"));
}

namespace scn {
	class SNK_API world_display_desc : public desc::schema_desc<world_display_desc, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "world_display_desc";
		using base_type = desc::desc_base;
		world_display_desc() = default;
		~world_display_desc() = default;
		world_display_desc(const world_display_desc&) = default;
		world_display_desc(world_display_desc&&) = default;
		world_display_desc& operator=(const world_display_desc&) = default;
		world_display_desc& operator=(world_display_desc&&) = default;

		virtual void copy_to(desc::desc_base& other) const override
		{
			copy_to_same(*this, other);
		}

		std::string world;
		display_camera_path camera;
		display_output output = display_output::object;
		std::int32_t z = 0;
		std::optional<display_anchors> anchors;
		std::optional<glm::vec4> uv_rect;

		BOOST_DESCRIBE_CLASS(world_display_desc, (), (world, camera, output, z, anchors, uv_rect), (), ())
	};

	// Anchors that are not finite, and a uv_rect that is not finite or shows nothing, are dropped with a warning.
	SNK_API void assemble_world_display(entt::registry& reg, entt::entity e, const world_display_desc& desc, std::string_view name);
}
