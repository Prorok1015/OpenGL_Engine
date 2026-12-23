#pragma once
#include <snk/common/snk_api.h>
#include <snk/desc/desc_hints.hpp>
#include <snk/desc/desc_schema_desc.h>
#include <snk/model_codec/res_tag.h>
#include <boost/describe.hpp>
#include <entt/fwd.hpp>
#include <glm/glm.hpp>
#include <optional>
#include <string_view>

namespace scn
{
	// What a node looks like in one state in place of its own: what is not given stays the node's own.
	struct ui_state_look
	{
		std::optional<glm::vec4> color;
		std::optional<res::tag> texture;
		std::optional<glm::vec4> uv_rect;

		bool operator==(const ui_state_look&) const = default;
	};
	BOOST_DESCRIBE_STRUCT(ui_state_look, (), (color, texture, uv_rect))

	// The looks of a node with a ui_image or a text (of a look, a text takes the colour) in the states of its element
	// (ui_states_of), so the label of a button has a style of its own and follows the button (#1786). Of the states the element is
	// in, the first in this order that has a look is shown: disabled, pressed, hovered, focused. It is looked up when the node is
	// drawn: nothing writes the ui_image or the text, so whoever changes them in a state finds the change after it.
	struct ui_style
	{
		std::optional<ui_state_look> disabled;
		std::optional<ui_state_look> pressed;
		std::optional<ui_state_look> hovered;
		std::optional<ui_state_look> focused;

		bool operator==(const ui_style&) const = default;
	};

	class ui_style_desc;
}

namespace desc
{
	template<>
	inline constexpr auto field_attrs<scn::ui_state_look> = attrs(
		f("color").color().tooltip("In place of the node's colour; none: the node's own"),
		f("texture").filter("txm.desc").tooltip("In place of the image's texture; none: the image's own"),
		f("uv_rect").tooltip("In place of the image's uv_rect; none: the image's own"));

	template<>
	inline constexpr auto field_attrs<scn::ui_style_desc> = attrs(
		f("disabled").ref("ui_state_look").tooltip("The look of a disabled element; none: as without the state"),
		f("pressed").ref("ui_state_look").tooltip("The look under a press; none: the look of hovered"),
		f("hovered").ref("ui_state_look").tooltip("The look under the pointer; none: the look of focused"),
		f("focused").ref("ui_state_look").tooltip("The look of the element that has the keyboard focus; none: the node's own"));
}

namespace scn
{
	class SNK_API ui_style_desc : public desc::schema_desc<ui_style_desc, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "ui_style_desc";
		using base_type = desc::desc_base;
		ui_style_desc() = default;
		~ui_style_desc() = default;
		ui_style_desc(const ui_style_desc&) = default;
		ui_style_desc(ui_style_desc&&) = default;
		ui_style_desc& operator=(const ui_style_desc&) = default;
		ui_style_desc& operator=(ui_style_desc&&) = default;

		std::optional<ui_state_look> disabled;
		std::optional<ui_state_look> pressed;
		std::optional<ui_state_look> hovered;
		std::optional<ui_state_look> focused;

		BOOST_DESCRIBE_CLASS(ui_style_desc, (), (disabled, pressed, hovered, focused), (), ())
	};

	SNK_API void assemble_ui_style(entt::registry& reg, entt::entity e, const ui_style_desc& desc, std::string_view name);
}
