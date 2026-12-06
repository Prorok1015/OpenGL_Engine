#pragma once
#include <snk/desc/desc_hints.hpp>
#include <snk/desc/desc_schema_desc.h>
#include <snk/ecs/ecs_system.h>
#include <snk/common/snk_api.h>
#include <boost/describe.hpp>
#include <entt/fwd.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// UI layout of a world (UI_SURFACES 6, #1635): anchors and offsets in UI units, origin at the top-left corner of the
// ui_root, y down. One UI unit is viewport / ui_root.size pixels of the world's layout camera.

namespace scn
{
	class ui_root_desc;
	class ui_anchor_desc;
	class ui_capture_desc;
}

namespace desc
{
	template<>
	inline constexpr auto field_attrs<scn::ui_root_desc> = attrs(
		f("size").tooltip("Size of the layout in UI units; the world's camera viewport covers it"));

	template<>
	inline constexpr auto field_attrs<scn::ui_anchor_desc> = attrs(
		f("min").tooltip("Top-left anchor as a fraction of the parent rect (0..1)"),
		f("max").tooltip("Bottom-right anchor as a fraction of the parent rect (0..1)"),
		f("offset_min").tooltip("UI units added to the top-left anchor"),
		f("offset_max").tooltip("UI units added to the bottom-right anchor"),
		f("pivot").tooltip("Pivot as a fraction of the element's own rect; stored, not used by the layout yet"));

	template<>
	inline constexpr auto field_attrs<scn::ui_capture_desc> = attrs(
		f("keyboard").tooltip("The world takes the keyboard while this element is laid out"));
}

namespace scn
{
	// The root of a world's layout: rect {0, 0}..size.
	struct ui_root
	{
		glm::vec2 size{ 1920.f, 1080.f };

		bool operator==(const ui_root&) const = default;
	};

	// rect.min = parent.min + parent_size * min + offset_min, rect.max = parent.min + parent_size * max + offset_max; the
	// parent is the nearest ancestor with a ui_anchor, else the ui_root.
	struct ui_anchor
	{
		glm::vec2 min{ 0.f };
		glm::vec2 max{ 0.f };
		glm::vec2 offset_min{ 0.f };
		glm::vec2 offset_max{ 0.f };
		glm::vec2 pivot{ 0.5f };

		bool operator==(const ui_anchor&) const = default;
	};

	// The element takes the pointer over its rect (inp::input_capture of its world); `keyboard` takes the keyboard too.
	// Only an element with a ui_anchor has a rect: on a node without one, or on the ui_root itself, it is ignored.
	struct ui_capture
	{
		bool keyboard = false;

		bool operator==(const ui_capture&) const = default;
	};

	// Written by the layout: the element's rect in UI units. Derived, never saved.
	struct ui_rect
	{
		glm::vec2 min{ 0.f };
		glm::vec2 max{ 0.f };

		bool operator==(const ui_rect&) const = default;
	};

	// World ctx: grows when a ui_rect, the root's size or the camera's viewport size changed since the layout's last run.
	struct ui_layout_state
	{
		std::uint64_t generation = 0;
	};

	// World ctx: why the world's layout is not done as it is written; `generation` grows when the rows change.
	struct ui_layout_problems
	{
		std::vector<std::string> rows;
		std::uint64_t generation = 0;
	};

	class SNK_API ui_root_desc : public desc::schema_desc<ui_root_desc, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "ui_root_desc";
		using base_type = desc::desc_base;
		ui_root_desc() = default;
		~ui_root_desc() = default;
		ui_root_desc(const ui_root_desc&) = default;
		ui_root_desc(ui_root_desc&&) = default;
		ui_root_desc& operator=(const ui_root_desc&) = default;
		ui_root_desc& operator=(ui_root_desc&&) = default;

		glm::vec2 size{ 1920.f, 1080.f };

		BOOST_DESCRIBE_CLASS(ui_root_desc, (), (size), (), ())
	};

	class SNK_API ui_anchor_desc : public desc::schema_desc<ui_anchor_desc, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "ui_anchor_desc";
		using base_type = desc::desc_base;
		ui_anchor_desc() = default;
		~ui_anchor_desc() = default;
		ui_anchor_desc(const ui_anchor_desc&) = default;
		ui_anchor_desc(ui_anchor_desc&&) = default;
		ui_anchor_desc& operator=(const ui_anchor_desc&) = default;
		ui_anchor_desc& operator=(ui_anchor_desc&&) = default;

		glm::vec2 min{ 0.f };
		glm::vec2 max{ 0.f };
		glm::vec2 offset_min{ 0.f };
		glm::vec2 offset_max{ 0.f };
		glm::vec2 pivot{ 0.5f };

		BOOST_DESCRIBE_CLASS(ui_anchor_desc, (), (min, max, offset_min, offset_max, pivot), (), ())
	};

	class SNK_API ui_capture_desc : public desc::schema_desc<ui_capture_desc, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "ui_capture_desc";
		using base_type = desc::desc_base;
		ui_capture_desc() = default;
		~ui_capture_desc() = default;
		ui_capture_desc(const ui_capture_desc&) = default;
		ui_capture_desc(ui_capture_desc&&) = default;
		ui_capture_desc& operator=(const ui_capture_desc&) = default;
		ui_capture_desc& operator=(ui_capture_desc&&) = default;

		bool keyboard = false;

		BOOST_DESCRIBE_CLASS(ui_capture_desc, (), (keyboard), (), ())
	};

	SNK_API void assemble_ui_root(entt::registry& reg, entt::entity e, const ui_root_desc& desc, std::string_view name);
	SNK_API void assemble_ui_anchor(entt::registry& reg, entt::entity e, const ui_anchor_desc& desc, std::string_view name);
	SNK_API void assemble_ui_capture(entt::registry& reg, entt::entity e, const ui_capture_desc& desc, std::string_view name);

	// frame_height / reference_height * player_scale: how many pixels one UI unit takes.
	SNK_API float ui_scale(float frame_height, float reference_height = 1080.f, float player_scale = 1.f);
	// The ui_root.size that fills `viewport_px` at `scale` pixels per UI unit.
	SNK_API glm::vec2 ui_root_size_for(glm::ivec2 viewport_px, float scale);

	// Registers "scn::ui_layout" (post_update, runs in Edit): lays out the world's ui_root through its first camera in
	// node order (only the node tree under the world root counts, for both), writes ui_rect, ui_layout_state and
	// ui_layout_problems. Outside Edit, once an element captures, the layout owns the world's inp::input_capture whole and
	// rewrites it every frame; its regions are pixels of that camera's viewport with its top-left corner as the origin.
	// In Edit the layout is a preview: the capture it wrote is cleared.
	SNK_API void init_ui_layout_system(ecs::system_factory& factory);
}
