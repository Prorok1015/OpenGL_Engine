#pragma once
#include <snk/desc/desc_hints.hpp>
#include <snk/desc/desc_schema_desc.h>
#include <snk/common/snk_api.h>
#include <boost/describe.hpp>
#include <entt/fwd.hpp>
#include <glm/glm.hpp>
#include <string_view>

// The outline, the glow and the shadow of a text (EPIC-68 section 4.6, #1660). A component of its own beside the
// text_component of the entity: a text without effects pays nothing, and an effect never changes the layout.

namespace scn
{
	class text_effects_desc;
}

namespace desc
{
	// The ranges are rnd::text_effect_reach and rnd::text_shadow_reach.
	template<>
	inline constexpr auto field_attrs<scn::text_effects_desc> = attrs(
		f("outline_width").range(0, 0.125, 0.005)
			.tooltip("In ems, outwards from the letters; 0: no outline. Outline and glow take 0.125 together. The outline goes under the letters too, so a half-transparent text shows it"),
		f("outline_color").color().tooltip("The opacity of the text's color multiplies it; a cutout text draws it opaque"),
		f("glow_radius").range(0, 0.125, 0.005)
			.tooltip("In ems, from the outer edge of the outline to where the glow ends; 0: no glow. A cutout text has none"),
		f("glow_color").color().tooltip("The opacity of the text's color multiplies it"),
		f("shadow_offset").range(-0.11, 0.11, 0.005)
			.tooltip("In ems, right and down; 0, 0 without a softness: no shadow. At most 0.11 on each axis"),
		f("shadow_softness").range(0, 0.125, 0.005)
			.tooltip("In ems, how far the edge of the shadow is blurred. Outline and softness take 0.125 together. No effect on a cutout text"),
		f("shadow_color").color().tooltip("The opacity of the text's color multiplies it; a cutout text draws it opaque"));
}

namespace scn
{
	// Every size is a part of the text's em, so an effect grows with the text. What does not fit in the distance field of
	// the letters is cut and gives a row in Problems.
	struct text_effects
	{
		float outline_width = 0.f;
		glm::vec4 outline_color{ 0.f, 0.f, 0.f, 1.f };
		float glow_radius = 0.f;
		glm::vec4 glow_color{ 1.f };
		glm::vec2 shadow_offset{ 0.f };
		float shadow_softness = 0.f;
		glm::vec4 shadow_color{ 0.f, 0.f, 0.f, 0.5f };

		bool operator==(const text_effects&) const = default;
	};

	class SNK_API text_effects_desc : public desc::schema_desc<text_effects_desc, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "text_effects_desc";
		using base_type = desc::desc_base;
		text_effects_desc() = default;
		~text_effects_desc() = default;
		text_effects_desc(const text_effects_desc&) = default;
		text_effects_desc(text_effects_desc&&) = default;
		text_effects_desc& operator=(const text_effects_desc&) = default;
		text_effects_desc& operator=(text_effects_desc&&) = default;

		float outline_width = 0.f;
		glm::vec4 outline_color{ 0.f, 0.f, 0.f, 1.f };
		float glow_radius = 0.f;
		glm::vec4 glow_color{ 1.f };
		glm::vec2 shadow_offset{ 0.f };
		float shadow_softness = 0.f;
		glm::vec4 shadow_color{ 0.f, 0.f, 0.f, 0.5f };

		BOOST_DESCRIBE_CLASS(text_effects_desc, (), (outline_width, outline_color, glow_radius, glow_color, shadow_offset,
			shadow_softness, shadow_color), (), ())
	};

	SNK_API void assemble_text_effects(entt::registry& reg, entt::entity e, const text_effects_desc& desc, std::string_view name);
}
