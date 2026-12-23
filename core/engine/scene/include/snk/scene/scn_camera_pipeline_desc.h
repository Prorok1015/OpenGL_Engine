#pragma once
#include <snk/desc/desc_hints.hpp>
#include <snk/desc/desc_schema_desc.h>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/scn_ecs_assembler.h>
#include <snk/common/snk_api.h>

#include <boost/describe.hpp>

#include <cstdint>
#include <optional>
#include <string_view>

namespace scn {
	BOOST_DESCRIBE_ENUM(camera_refresh, every_frame, on_request)
	BOOST_DESCRIBE_STRUCT(ortho_rect, (), (left, right, top, bottom))

	class camera_pipeline_desc;
}

// Declared before the class so that the serializer generated for schema_desc sees the attributes.
namespace desc {
	template<>
	struct enum_names<scn::camera_refresh> {
		static constexpr std::string_view name = "camera_refresh";
	};

	template<>
	inline constexpr auto field_attrs<scn::ortho_rect> = attrs(
		f("left"), f("right"), f("top"), f("bottom"));

	template<>
	inline constexpr auto field_attrs<scn::camera_pipeline_desc> = attrs(
		f("pipeline").filter("pipeline.desc").write_if_not_default().tooltip("A res:// or engine:// pipeline desc that draws this camera; empty: the project's default"),
		f("cull_mask").write_if_not_default().tooltip("Layers the camera draws, bit i is layer i. The sky and the lights are not cut"),
		f("refresh").write_if_not_default().tooltip("Draw every frame, or only on request: then the camera's target texture keeps its picture. A camera of the window draws every frame"),
		f("rect").ref("ortho_rect").tooltip("What the camera sees, in world units from its place, y down, instead of ortho_size. Only with \"projection\": \"ortho\" of the camera_desc"));
}

namespace scn {
	class SNK_API camera_pipeline_desc : public desc::schema_desc<camera_pipeline_desc, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "camera_pipeline_desc";
		using base_type = desc::desc_base;
		camera_pipeline_desc() = default;
		~camera_pipeline_desc() = default;
		camera_pipeline_desc(const camera_pipeline_desc&) = default;
		camera_pipeline_desc(camera_pipeline_desc&&) = default;
		camera_pipeline_desc& operator=(const camera_pipeline_desc&) = default;
		camera_pipeline_desc& operator=(camera_pipeline_desc&&) = default;

		virtual void copy_to(desc::desc_base& other) const override
		{
			copy_to_same(*this, other);
		}

		res::tag pipeline;
		std::uint32_t cull_mask = ~std::uint32_t{ 0 };
		camera_refresh refresh = camera_refresh::every_frame;
		std::optional<ortho_rect> rect;

		BOOST_DESCRIBE_CLASS(camera_pipeline_desc, (), (pipeline, cull_mask, refresh, rect), (), ())
	};

	// A pipeline that is not a res:// or engine:// tag and an empty or non-finite rect are dropped with a warning.
	SNK_API void assemble_camera_pipeline(entt::registry& reg, entt::entity e, const camera_pipeline_desc& desc, const std::string_view name);
}
