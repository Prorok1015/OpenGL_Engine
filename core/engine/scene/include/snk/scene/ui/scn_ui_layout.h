#pragma once
#include <snk/desc/desc_hints.hpp>
#include <snk/desc/desc_schema_desc.h>
#include <snk/model_codec/res_tag.h>
#include <snk/ecs/ecs_system.h>
#include <snk/common/snk_api.h>
#include <boost/describe.hpp>
#include <entt/fwd.hpp>
#include <glm/glm.hpp>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// UI layout of a world (UI_SURFACES 6, #1635): anchors and offsets in UI units, origin at the top-left corner of the
// ui_root, y down. One UI unit is viewport / ui_root.size pixels of the world's layout camera. In the world the plane has
// y up: the UI point (x, y) is at (x, -y, 0) (#1636).

namespace scn
{
	class ui_root_desc;
	class ui_anchor_desc;
	class ui_capture_desc;
	class ui_image_desc;
	class ui_scroll_area_desc;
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
		f("keyboard").tooltip("The world takes the keyboard while this element is laid out"),
		f("disabled").tooltip("The element and what is under it take the pointer and do not react to it"),
		f("focusable").write_if_not_default().tooltip("A press on the element gives its world the focus and the keyboard"),
		f("draggable").write_if_not_default().tooltip("A move of the pointer drags the element instead of scrolling the list it is in"));

	template<>
	inline constexpr auto field_attrs<scn::ui_scroll_area_desc> = attrs(
		f("content").tooltip("Width and height of the content in UI units; on an axis where it fits the node's rect there is nothing to scroll"));

	template<>
	inline constexpr auto field_attrs<scn::ui_image_desc> = attrs(
		f("texture").filter("txm.desc").write_if_valid().tooltip("A .txm.desc tag; empty: a plain fill"),
		f("uv_rect").tooltip("The part of the texture to show: offset x, y from the bottom left, then scale x, y"),
		f("color").color().tooltip("Multiplies the texture"),
		f("border").tooltip("Nine-slice borders in UI units: left, top, right, bottom; all 0: a plain image"),
		f("uv_border").tooltip("The same borders in the texture, as fractions of uv_rect"),
		f("premultiplied").tooltip("The texture's colour is multiplied by its alpha already, as in a camera's target"),
		f("size").tooltip("Width and height of a node outside a UI layout; a node with a ui_anchor takes its rect, and its own position, rotation and scale have no effect"));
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
	// `disabled`, for the elements under this one too: the pointer stops here as before, but no element hears a
	// ui_pointer_event or gets a ui_state (ui_states_of). Written by the prefab and the game.
	struct ui_capture
	{
		bool keyboard = false;
		bool disabled = false;
		// A press on it gives its world the focus (scn::ui_focus), and with it the keyboard.
		bool focusable = false;
		// A move of the pointer past ui/drag_threshold from a press on it, or on what is under it, drags it (scn::ui_drag)
		// instead of scrolling the list it is in.
		bool draggable = false;

		bool operator==(const ui_capture&) const = default;
	};

	// Written by the layout: the element's rect in UI units. Derived, never saved.
	struct ui_rect
	{
		glm::vec2 min{ 0.f };
		glm::vec2 max{ 0.f };

		bool operator==(const ui_rect&) const = default;
	};

	// Cuts what is under this node to the node's rect, with an anchor or without: a scroll container. The node's own image and text are not cut by it.
	// On a node without a ui_anchor the rect is its parent's; on the ui_root it is the whole layout.
	struct ui_clip
	{
	};

	// Written by the layout: the common part of the rects of every ui_clip above the node, in UI units. Every node under one
	// has it, with a ui_rect or without; max == min on an axis where nothing is left to show. Derived, never saved.
	struct ui_clip_rect
	{
		glm::vec2 min{ 0.f };
		glm::vec2 max{ 0.f };

		bool empty() const { return !(max.x > min.x && max.y > min.y); }

		bool operator==(const ui_clip_rect&) const = default;
	};

	// A node whose children scroll in two directions (#2261): the layout places them `offset` up and left of where the
	// anchors put them. Put a ui_clip on the same node to cut them to it. The wheel (with Shift: sideways) and a drag of the
	// pointer move `offset`; of nested containers the inner one first, until it is at its end. The anchors of the children
	// count from the node's rect, not from `content`. Not for a node with a ui_grid, which scrolls its own elements; a grid
	// as tall as the content inside an area makes every element at once.
	struct ui_scroll_area
	{
		// The size of what scrolls, in UI units from the node's top left corner: the prefab's or the game's to write.
		glm::vec2 content{ 0.f };
		// The game's or the input's to write; the layout keeps it in 0..max.
		glm::vec2 offset{ 0.f };
		// Written by the layout: how far `content` reaches past the node's rect.
		glm::vec2 max{ 0.f };
		std::array<std::uint64_t, 2> reserved{};

		bool operator==(const ui_scroll_area&) const = default;
	};

	// A picture or a panel. Laid out, it covers the element's ui_rect; on a node without one (a 3D world) it covers `size`
	// right and down from the node's origin, in the node's space. It shows, as a text does, until set_visible(false) puts
	// hidden_component on the node.
	struct ui_image
	{
		// Empty: a plain fill.
		res::tag texture{};
		// {offset.xy, scale.xy} in the texture, v up as in a material's sampler_uv_rects: the picture's top row is at v = 1.
		glm::vec4 uv_rect{ 0.f, 0.f, 1.f, 1.f };
		glm::vec4 color{ 1.f };
		// Nine-slice borders {left, top, right, bottom}: in UI units (in units of `size` without a layout) and as fractions
		// of uv_rect.
		glm::vec4 border{ 0.f };
		glm::vec4 uv_border{ 0.f };
		// The texture's colour is multiplied by its alpha already.
		bool premultiplied = false;
		glm::vec2 size{ 1.f };

		bool operator==(const ui_image&) const = default;
	};

	// World ctx: grows when a ui_rect, a ui_clip_rect, the root's size or the camera's viewport size changed since the layout's last run.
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
		bool disabled = false;
		bool focusable = false;
		bool draggable = false;

		BOOST_DESCRIBE_CLASS(ui_capture_desc, (), (keyboard, disabled, focusable, draggable), (), ())
	};

	class SNK_API ui_clip_desc : public desc::schema_desc<ui_clip_desc, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "ui_clip_desc";
		using base_type = desc::desc_base;
		ui_clip_desc() = default;
		~ui_clip_desc() = default;
		ui_clip_desc(const ui_clip_desc&) = default;
		ui_clip_desc(ui_clip_desc&&) = default;
		ui_clip_desc& operator=(const ui_clip_desc&) = default;
		ui_clip_desc& operator=(ui_clip_desc&&) = default;

		BOOST_DESCRIBE_CLASS(ui_clip_desc, (), (), (), ())
	};

	class SNK_API ui_image_desc : public desc::schema_desc<ui_image_desc, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "ui_image_desc";
		using base_type = desc::desc_base;
		ui_image_desc() = default;
		~ui_image_desc() = default;
		ui_image_desc(const ui_image_desc&) = default;
		ui_image_desc(ui_image_desc&&) = default;
		ui_image_desc& operator=(const ui_image_desc&) = default;
		ui_image_desc& operator=(ui_image_desc&&) = default;

		res::tag texture{};
		glm::vec4 uv_rect{ 0.f, 0.f, 1.f, 1.f };
		glm::vec4 color{ 1.f };
		glm::vec4 border{ 0.f };
		glm::vec4 uv_border{ 0.f };
		bool premultiplied = false;
		glm::vec2 size{ 1.f };

		BOOST_DESCRIBE_CLASS(ui_image_desc, (), (texture, uv_rect, color, border, uv_border, premultiplied, size), (), ())
	};

	class SNK_API ui_scroll_area_desc : public desc::schema_desc<ui_scroll_area_desc, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "ui_scroll_area_desc";
		using base_type = desc::desc_base;
		ui_scroll_area_desc() = default;
		~ui_scroll_area_desc() = default;
		ui_scroll_area_desc(const ui_scroll_area_desc&) = default;
		ui_scroll_area_desc(ui_scroll_area_desc&&) = default;
		ui_scroll_area_desc& operator=(const ui_scroll_area_desc&) = default;
		ui_scroll_area_desc& operator=(ui_scroll_area_desc&&) = default;

		glm::vec2 content{ 0.f };

		BOOST_DESCRIBE_CLASS(ui_scroll_area_desc, (), (content), (), ())
	};

	// Scrolls the area so that `point` of its content is in the middle of it, as near as its ends let. False, and nothing
	// changes, for a node without a ui_scroll_area and for one that is not laid out.
	SNK_API bool ui_scroll_area_to(entt::registry& reg, entt::entity area, glm::vec2 point);

	SNK_API void assemble_ui_scroll_area(entt::registry& reg, entt::entity e, const ui_scroll_area_desc& desc, std::string_view name);
	SNK_API void assemble_ui_root(entt::registry& reg, entt::entity e, const ui_root_desc& desc, std::string_view name);
	SNK_API void assemble_ui_anchor(entt::registry& reg, entt::entity e, const ui_anchor_desc& desc, std::string_view name);
	SNK_API void assemble_ui_capture(entt::registry& reg, entt::entity e, const ui_capture_desc& desc, std::string_view name);
	SNK_API void assemble_ui_clip(entt::registry& reg, entt::entity e, const ui_clip_desc& desc, std::string_view name);
	SNK_API void assemble_ui_image(entt::registry& reg, entt::entity e, const ui_image_desc& desc, std::string_view name);

	// The element's space in the world: the origin at the rect's top-left corner, x right, y up, one UI unit long. What a
	// laid element draws goes through this matrix, not its world_transform; the transform of the ui_root's node is not applied.
	SNK_API glm::mat4 ui_element_matrix(const ui_rect& rect);

	// frame_height / reference_height * player_scale: how many pixels one UI unit takes.
	SNK_API float ui_scale(float frame_height, float reference_height = 1080.f, float player_scale = 1.f);
	// The ui_root.size that fills `viewport_px` at `scale` pixels per UI unit.
	SNK_API glm::vec2 ui_root_size_for(glm::ivec2 viewport_px, float scale);

	// Registers "scn::ui_layout" (post_update, runs in Edit): lays out the world's ui_root through its first camera in
	// node order (only the node tree under the world root counts, for both), writes ui_rect, ui_clip_rect, ui_layout_state
	// and ui_layout_problems (a laid ui_image or text with a transform of its own is one). Outside Edit, once an element captures, the layout owns the world's inp::input_capture whole and
	// rewrites it every frame; its regions are pixels of that camera's viewport with its top-left corner as the origin,
	// without what a ui_clip hides.
	// Whenever ui_layout_state grows, every camera of the world with a camera_pipeline is asked to redraw.
	// In Edit the layout is a preview: the capture it wrote is cleared.
	SNK_API void init_ui_layout_system(ecs::system_factory& factory);
}
