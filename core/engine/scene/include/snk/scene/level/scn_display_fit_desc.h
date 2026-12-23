#pragma once
#include <snk/desc/desc_hints.hpp>
#include <snk/desc/desc_schema_desc.h>
#include <snk/scene/level/scn_display_fit.h>
#include <snk/common/snk_api.h>

#include <boost/describe.hpp>
#include <entt/fwd.hpp>

#include <string_view>

namespace scn {
	BOOST_DESCRIBE_ENUM(display_fit_mode, fixed, resize)

	class display_fit_desc;
}

// Declared before the class so that the serializer generated for schema_desc sees the attributes.
namespace desc {
	template<>
	struct enum_names<scn::display_fit_mode> {
		static constexpr std::string_view name = "display_fit_mode";
	};

	template<>
	inline constexpr auto field_attrs<scn::display_fit_desc> = attrs(
		f("mode").write_if_not_default().tooltip("screen displays. fixed: the shown world stays as it is; resize: its camera takes the pixels of the display"),
		f("reference_height").write_if_not_default().tooltip("Height of the main view in pixels at which one UI unit is one pixel"),
		f("player_scale").write_if_not_default().tooltip("Multiplies the size of a UI unit, as the player's UI scale"),
		f("system_scale").write_if_not_default().tooltip("resize: the scale of the monitor (150 % in Windows) multiplies the size of a UI unit too, up to 1.5. Not in the editor, where the game is drawn in a panel, unless ui/system_scale is set"));
}

namespace scn {
	class SNK_API display_fit_desc : public desc::schema_desc<display_fit_desc, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "display_fit_desc";
		using base_type = desc::desc_base;
		display_fit_desc() = default;
		~display_fit_desc() = default;
		display_fit_desc(const display_fit_desc&) = default;
		display_fit_desc(display_fit_desc&&) = default;
		display_fit_desc& operator=(const display_fit_desc&) = default;
		display_fit_desc& operator=(display_fit_desc&&) = default;

		virtual void copy_to(desc::desc_base& other) const override
		{
			copy_to_same(*this, other);
		}

		display_fit_mode mode = display_fit_mode::fixed;
		float reference_height = 1080.f;
		float player_scale = 1.f;
		bool system_scale = true;

		BOOST_DESCRIBE_CLASS(display_fit_desc, (), (mode, reference_height, player_scale, system_scale), (), ())
	};

	SNK_API void assemble_display_fit(entt::registry& reg, entt::entity e, const display_fit_desc& desc, std::string_view name);
}
