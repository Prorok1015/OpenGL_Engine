#pragma once
#include <snk/desc/desc_hints.hpp>
#include <snk/desc/desc_schema_desc.h>
#include <snk/scene/scn_ecs_assembler.h>
#include <snk/common/snk_api.h>

#include <boost/describe.hpp>
#include <glm/glm.hpp>

namespace scn {
	class directional_light_desc;
}

// The schema of the light: all four fields are vec4 (w of the direction is 0, w of a colour is its alpha). Declared before
// the class so that the serializer generated for schema_desc sees the attributes.
namespace desc {
	template<>
	inline constexpr auto field_attrs<scn::directional_light_desc> = attrs(
		f("direction").range(-1, 1, 0.01).tooltip("Where the light goes, relative to the node: turning the node turns the light"),
		f("diffuse").color(),
		f("ambient").color(),
		f("specular").color(),
		f("cast_shadows").write_if_not_default().tooltip("Objects throw shadows of this light; the first such light of a world alone does"),
		f("shadow_distance").range(1, 500, 1).write_if_not_default().tooltip("How far from the camera shadows are drawn"),
		f("shadow_bias").range(0, 0.1, 0.0001).write_if_not_default().tooltip("How far something must be in front of a surface to shade it, in world units; raise it if lit surfaces show stripes"));
}

namespace scn {
	class SNK_API directional_light_desc : public desc::schema_desc<directional_light_desc, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "directional_light_desc";
		using base_type = desc::desc_base;
		directional_light_desc() = default;
		~directional_light_desc() = default;
		directional_light_desc(const directional_light_desc&) = default;
		directional_light_desc(directional_light_desc&&) = default;
		directional_light_desc& operator=(const directional_light_desc&) = default;
		directional_light_desc& operator=(directional_light_desc&&) = default;

		glm::vec4 direction{ -0.2f, -1.0f, -0.3f, 0.0 };
		glm::vec4 diffuse{ 0.5f, 0.5f, 0.5f, 1.f };
		glm::vec4 ambient{ 0.2f, 0.2f, 0.2f, 1.f };
		glm::vec4 specular{ 1 };
		bool cast_shadows = false;
		float shadow_distance = 30.f;
		float shadow_bias = 0.0005f;

		BOOST_DESCRIBE_CLASS(directional_light_desc, (), (direction, diffuse, ambient, specular, cast_shadows, shadow_distance, shadow_bias), (), ())
	};

	void assemble_directional_light(entt::registry& reg, entt::entity e, const directional_light_desc& desc, const std::string_view name);
}
