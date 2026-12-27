#pragma once
#include <snk/desc/desc_hints.hpp>
#include <snk/desc/desc_schema_desc.h>
#include <snk/common/snk_api.h>
#include <boost/describe.hpp>
#include <entt/fwd.hpp>
#include <glm/glm.hpp>
#include <string_view>

// The lights with a place in the world (#2043). They light by the shaders of phong_model_lib.frag and throw no shadows.

namespace scn
{
	class point_light_desc;
	class spot_light_desc;
}

namespace desc
{
	template<>
	inline constexpr auto field_attrs<scn::point_light_desc> = attrs(
		f("color").color().tooltip("The opacity does not count"),
		f("intensity").range(0, 100, 0.1).tooltip("How bright a surface one unit away is; it falls with the square of the distance"),
		f("range").range(0.01, 1000, 0.1).tooltip("Where the light ends, in world units; the scale of the node does not count"));

	template<>
	inline constexpr auto field_attrs<scn::spot_light_desc> = attrs(
		f("color").color().tooltip("The opacity does not count"),
		f("intensity").range(0, 100, 0.1).tooltip("How bright a surface one unit away is; it falls with the square of the distance"),
		f("range").range(0.01, 1000, 0.1).tooltip("Where the light ends, in world units; the scale of the node does not count"),
		f("inner_angle").range(0, 89, 0.5).tooltip("Degrees from the axis to where the light begins to fade"),
		f("outer_angle").range(1, 89, 0.5).tooltip("Degrees from the axis to the edge of the light. The node shines along its -Z, as a camera looks"));
}

namespace scn
{
	struct point_light
	{
		glm::vec4 color{ 1.f };
		float intensity = 1.f;
		float range = 5.f;
	};

	struct spot_light
	{
		glm::vec4 color{ 1.f };
		float intensity = 1.f;
		float range = 5.f;
		// Degrees from the axis.
		float inner_angle = 20.f;
		float outer_angle = 30.f;
	};

	class SNK_API point_light_desc : public desc::schema_desc<point_light_desc, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "point_light_desc";
		using base_type = desc::desc_base;
		point_light_desc() = default;
		~point_light_desc() = default;
		point_light_desc(const point_light_desc&) = default;
		point_light_desc(point_light_desc&&) = default;
		point_light_desc& operator=(const point_light_desc&) = default;
		point_light_desc& operator=(point_light_desc&&) = default;

		glm::vec4 color{ 1.f };
		float intensity = 1.f;
		float range = 5.f;

		BOOST_DESCRIBE_CLASS(point_light_desc, (), (color, intensity, range), (), ())
	};

	class SNK_API spot_light_desc : public desc::schema_desc<spot_light_desc, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "spot_light_desc";
		using base_type = desc::desc_base;
		spot_light_desc() = default;
		~spot_light_desc() = default;
		spot_light_desc(const spot_light_desc&) = default;
		spot_light_desc(spot_light_desc&&) = default;
		spot_light_desc& operator=(const spot_light_desc&) = default;
		spot_light_desc& operator=(spot_light_desc&&) = default;

		glm::vec4 color{ 1.f };
		float intensity = 1.f;
		float range = 5.f;
		float inner_angle = 20.f;
		float outer_angle = 30.f;

		BOOST_DESCRIBE_CLASS(spot_light_desc, (), (color, intensity, range, inner_angle, outer_angle), (), ())
	};

	SNK_API void assemble_point_light(entt::registry& reg, entt::entity e, const point_light_desc& desc, std::string_view name);
	SNK_API void assemble_spot_light(entt::registry& reg, entt::entity e, const spot_light_desc& desc, std::string_view name);
}
