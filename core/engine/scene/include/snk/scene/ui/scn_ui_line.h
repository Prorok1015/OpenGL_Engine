#pragma once
#include <snk/desc/desc_hints.hpp>
#include <snk/desc/desc_schema_desc.h>
#include <snk/common/snk_api.h>
#include <boost/describe.hpp>
#include <entt/fwd.hpp>
#include <glm/glm.hpp>
#include <array>
#include <cstdint>
#include <string_view>
#include <vector>

namespace scn
{
	class ui_line_desc;
}

namespace desc
{
	template<>
	inline constexpr auto field_attrs<scn::ui_line_desc> = attrs(
		f("points").tooltip("The corners of the line, in UI units from the top left corner of the element's rect"),
		f("width").tooltip("Thickness in UI units"),
		f("color").color());
}

namespace scn
{
	// A straight or broken line between points of a UI layout (#2261), on a node with a ui_anchor. Drawn in the order of the
	// tree like an image, cut by the ui_clip above it; it takes no pointer.
	struct ui_line
	{
		std::vector<glm::vec2> points;
		float width = 2.f;
		glm::vec4 color{ 1.f };
		std::array<std::uint64_t, 2> reserved{};

		bool operator==(const ui_line&) const = default;
	};

	class SNK_API ui_line_desc : public desc::schema_desc<ui_line_desc, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "ui_line_desc";
		using base_type = desc::desc_base;
		ui_line_desc() = default;
		~ui_line_desc() = default;
		ui_line_desc(const ui_line_desc&) = default;
		ui_line_desc(ui_line_desc&&) = default;
		ui_line_desc& operator=(const ui_line_desc&) = default;
		ui_line_desc& operator=(ui_line_desc&&) = default;

		std::vector<glm::vec2> points;
		float width = 2.f;
		glm::vec4 color{ 1.f };

		BOOST_DESCRIBE_CLASS(ui_line_desc, (), (points, width, color), (), ())
	};

	SNK_API void assemble_ui_line(entt::registry& reg, entt::entity e, const ui_line_desc& desc, std::string_view name);
}
