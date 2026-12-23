#pragma once
#include <snk/desc/desc_hints.hpp>
#include <snk/desc/desc_schema_desc.h>
#include <snk/model_codec/res_tag.h>
#include <snk/common/snk_api.h>
#include <boost/describe.hpp>
#include <entt/fwd.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <string>
#include <string_view>

// Text on an entity (EPIC-68 section 4.3, #1655): what to write, with which font, how big and how laid out. The layout
// and its cache live in the engine's text services, never in the component.

namespace ds
{
	class app_data_storage;
}

namespace res
{
	class resource_system;
}

namespace scn
{
	class text_desc;

	enum class text_wrap : std::uint8_t
	{
		none,
		// At spaces and after hyphens and dashes; a word longer than the line is cut like `character`.
		word,
		character,
	};
	BOOST_DESCRIBE_ENUM(text_wrap, none, word, character)

	enum class text_overflow : std::uint8_t
	{
		visible,
		// The lines past the limit are dropped; what is wider than the box is left to the renderer's clip.
		clip,
		// "..." ends the last kept line.
		ellipsis,
	};
	BOOST_DESCRIBE_ENUM(text_overflow, visible, clip, ellipsis)

	enum class text_align_h : std::uint8_t
	{
		left,
		center,
		right,
	};
	BOOST_DESCRIBE_ENUM(text_align_h, left, center, right)

	enum class text_align_v : std::uint8_t
	{
		top,
		middle,
		bottom,
	};
	BOOST_DESCRIBE_ENUM(text_align_v, top, middle, bottom)

	// Which engine material draws the text (EPIC-68 section 4.5): blended, or cut out at the edge with depth written.
	enum class text_render_mode : std::uint8_t
	{
		blend,
		cutout,
	};
	BOOST_DESCRIBE_ENUM(text_render_mode, blend, cutout)
}

namespace desc
{
	template<>
	inline constexpr auto field_attrs<scn::text_desc> = attrs(
		f("text").tooltip("UTF-8; \\n starts a line, invalid UTF-8 shows U+FFFD"),
		f("font").filter("font.desc").write_if_valid().tooltip("A .font.desc tag; empty: the SDK's default font"),
		f("size").range(0, 100000, 0.1).tooltip("Height of an em in the units of the entity's space"),
		f("color").color().tooltip("Multiplies the glyphs"),
		f("align_h").tooltip("Horizontal alignment inside the box"),
		f("align_v").tooltip("Vertical alignment inside the box"),
		f("box").range(0, 100000, 1)
			.tooltip("Width and height in the same units; a width of 0 is one line, a height of 0 has no limit. Not used in a UI layout: the rect of the element is the box"),
		f("wrap").tooltip("none: one line; word: at spaces and hyphens; character: anywhere"),
		f("overflow").tooltip("What happens past max_lines or the box height"),
		f("max_lines").tooltip("0: no limit"),
		f("line_spacing").range(0, 100, 0.05).tooltip("Multiplies the font's line height"),
		f("render_mode").tooltip("blend: smooth edges; cutout: hard edges that write depth"),
		f("pixel_snap").tooltip("Snaps the glyphs to the pixels the camera draws into: the screen's under display_fit resize"));

	template<>
	struct enum_names<scn::text_wrap> {
		static constexpr std::string_view name = "text_wrap";
	};

	template<>
	struct enum_names<scn::text_overflow> {
		static constexpr std::string_view name = "text_overflow";
	};

	template<>
	struct enum_names<scn::text_align_h> {
		static constexpr std::string_view name = "text_align_h";
	};

	template<>
	struct enum_names<scn::text_align_v> {
		static constexpr std::string_view name = "text_align_v";
	};

	template<>
	struct enum_names<scn::text_render_mode> {
		static constexpr std::string_view name = "text_render_mode";
	};
}

namespace scn
{
	// Every field is in the module layout key from the start (EPIC-68 section 4.3): a field added later is a new
	// layout_revision.
	struct text_component
	{
		std::string text;
		// Empty: the SDK's default font (default_font).
		res::tag font{};
		float size = 1.f;
		glm::vec4 color{ 1.f };
		text_align_h align_h = text_align_h::left;
		text_align_v align_v = text_align_v::top;
		// An element of a UI layout has its ui_rect in place of the box and of the entity's transform.
		glm::vec2 box{ 0.f };
		text_wrap wrap = text_wrap::word;
		text_overflow overflow = text_overflow::visible;
		std::uint32_t max_lines = 0;
		float line_spacing = 1.f;
		text_render_mode render_mode = text_render_mode::blend;
		bool pixel_snap = true;

		bool operator==(const text_component&) const = default;
	};

	class SNK_API text_desc : public desc::schema_desc<text_desc, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "text_desc";
		using base_type = desc::desc_base;
		text_desc() = default;
		~text_desc() = default;
		text_desc(const text_desc&) = default;
		text_desc(text_desc&&) = default;
		text_desc& operator=(const text_desc&) = default;
		text_desc& operator=(text_desc&&) = default;

		std::string text;
		res::tag font{};
		float size = 1.f;
		glm::vec4 color{ 1.f };
		text_align_h align_h = text_align_h::left;
		text_align_v align_v = text_align_v::top;
		glm::vec2 box{ 0.f };
		text_wrap wrap = text_wrap::word;
		text_overflow overflow = text_overflow::visible;
		std::uint32_t max_lines = 0;
		float line_spacing = 1.f;
		text_render_mode render_mode = text_render_mode::blend;
		bool pixel_snap = true;

		BOOST_DESCRIBE_CLASS(text_desc, (), (text, font, size, color, align_h, align_v, box, wrap, overflow, max_lines,
			line_spacing, render_mode, pixel_snap), (), ())
	};

	SNK_API void assemble_text(entt::registry& reg, entt::entity e, const text_desc& desc, std::string_view name);

	// What to measure: the layout fields of a text_component. The view must outlive the call only. measure_text takes
	// it by reference: it never grows, a new field is a new struct and an overload (docs/abi/changes/README.md, #1412).
	struct text_measure_request
	{
		std::string_view text;
		// Empty: the SDK's default font.
		res::tag font{};
		float size = 1.f;
		glm::vec2 box{ 0.f };
		text_wrap wrap = text_wrap::word;
		text_overflow overflow = text_overflow::visible;
		std::uint32_t max_lines = 0;
		float line_spacing = 1.f;
		text_align_h align_h = text_align_h::left;
		text_align_v align_v = text_align_v::top;

		static text_measure_request of(const text_component& text)
		{
			return text_measure_request{ text.text, text.font, text.size, text.box, text.wrap, text.overflow,
				text.max_lines, text.line_spacing, text.align_h, text.align_v };
		}
	};

	struct text_measure
	{
		// The widest line and the lines' height, in the units of `size`.
		glm::vec2 size{ 0.f };
		std::uint32_t lines = 0;
		bool truncated = false;
		// False while a font of the chain loads (and when the engine has no text services): the rest is zero, not a
		// guess.
		bool ready = false;
		// Ready, but no font of the chain loaded (a missing or broken font file, a build without font support): the
		// text has no size because nothing was laid out, not because it is empty.
		bool font_missing = false;
	};

	// The size of a text before it is drawn (a list, a button as wide as its label). `services` is the caller's
	// storage: a game module passes its own, which sees the engine's text services. Main thread only.
	// While a changed font reloads: the size from before the change, ready.
	SNK_API text_measure measure_text(const ds::app_data_storage& services, const text_measure_request& request);

	// The font an empty `font` stands for.
	SNK_API res::tag default_font(const res::resource_system& resources);
}
