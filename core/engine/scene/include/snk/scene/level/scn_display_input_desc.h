#pragma once
#include <snk/desc/desc_hints.hpp>
#include <snk/desc/desc_schema_desc.h>
#include <snk/scene/level/scn_display_input.h>
#include <snk/common/snk_api.h>

#include <boost/describe.hpp>
#include <entt/fwd.hpp>

#include <string_view>

namespace scn {
	BOOST_DESCRIBE_ENUM(display_input_mode, pointer, none)

	class display_input_desc;
}

// Declared before the class so that the serializer generated for schema_desc sees the attributes.
namespace desc {
	template<>
	struct enum_names<scn::display_input_mode> {
		static constexpr std::string_view name = "display_input_mode";
	};

	template<>
	inline constexpr auto field_attrs<scn::display_input_desc> = attrs(
		f("mode").write_if_not_default().tooltip("pointer: the shown world is to get the cursor over this display; none: it only shows. No effect yet"),
		f("modal_to_world").write_if_not_default().tooltip("While the display is shown, nothing below it is to get input. No effect yet"));
}

namespace scn {
	class SNK_API display_input_desc : public desc::schema_desc<display_input_desc, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "display_input_desc";
		using base_type = desc::desc_base;
		display_input_desc() = default;
		~display_input_desc() = default;
		display_input_desc(const display_input_desc&) = default;
		display_input_desc(display_input_desc&&) = default;
		display_input_desc& operator=(const display_input_desc&) = default;
		display_input_desc& operator=(display_input_desc&&) = default;

		virtual void copy_to(desc::desc_base& other) const override
		{
			copy_to_same(*this, other);
		}

		display_input_mode mode = display_input_mode::pointer;
		bool modal_to_world = false;

		BOOST_DESCRIBE_CLASS(display_input_desc, (), (mode, modal_to_world), (), ())
	};

	SNK_API void assemble_display_input(entt::registry& reg, entt::entity e, const display_input_desc& desc, std::string_view name);
}
