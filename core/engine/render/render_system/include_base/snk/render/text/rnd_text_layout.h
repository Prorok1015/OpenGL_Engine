#pragma once

#include <snk/common/snk_api.h>
#include <snk/model_codec/res_tag.h>
#include <snk/render/text/rnd_text_shaper.h>

#include <array>
#include <cstdint>
#include <memory_resource>
#include <span>
#include <string_view>
#include <vector>

#include <glm/vec2.hpp>

namespace rnd
{
	enum class text_wrap : std::uint8_t
	{
		none,
		// At spaces and after hyphens and dashes; a word longer than the line is cut like `character`.
		word,
		character,
	};

	enum class text_overflow : std::uint8_t
	{
		visible,
		// The lines past the limit are dropped; what is wider than the box is left to the renderer's clip.
		clip,
		// "…" ends the last kept line (and, without wrapping, every line wider than the box).
		ellipsis,
	};

	enum class text_align_h : std::uint8_t { left, center, right };
	enum class text_align_v : std::uint8_t { top, middle, bottom };

	struct text_layout_params
	{
		std::string_view text;
		std::span<const res::tag> font_chain;
		// Height of an em in the units of the entity's space. Not > 0 or not finite (it comes from data): an empty run,
		// status ok.
		float size = 1.0f;
		// A width that is not > 0 or not finite: no wrapping and no width limit; the same for the height.
		glm::vec2 box{ 0.0f };
		text_wrap wrap = text_wrap::word;
		text_overflow overflow = text_overflow::visible;
		// 0: no limit.
		std::uint32_t max_lines = 0;
		float line_spacing = 1.0f;
		// A line wider than the box sticks out of it: on the right when left-aligned, equally on both sides when
		// centered, on the left when right-aligned.
		text_align_h align_h = text_align_h::left;
		text_align_v align_v = text_align_v::top;
	};

	// A glyph to draw, in the units of `size`, from the box's top-left corner with y down.
	struct glyph_quad
	{
		std::uint16_t font_index = 0;
		std::uint32_t glyph_index = 0;
		glm::vec2 position{ 0.0f };
		glm::vec2 extent{ 0.0f };
		// Byte index in text_layout_params::text of the character the glyph comes from.
		std::uint32_t cluster = 0;
		std::uint32_t line = 0;
		// Of the glyph's line, from the box's top edge: one value for every glyph of a line.
		float baseline = 0.0f;
		// The pen on the baseline with the shaper's offset: what a rasterizer's bitmap offset counts from.
		glm::vec2 origin{ 0.0f };
	};

	enum class layout_status : std::uint8_t
	{
		ok,
		// A font of the chain is still loading: nothing is laid out, ask again when it is in.
		not_ready,
	};

	struct glyph_run
	{
		layout_status status = layout_status::ok;
		// Glyphs that draw something; spaces and tabs move the pen only.
		std::vector<glyph_quad> quads;
		// The laid-out text: the widest line and the lines' height.
		glm::vec2 bounds{ 0.0f };
		std::uint32_t lines = 0;
		// Lines were dropped or a line was cut to the box.
		bool truncated = false;
		// overflow: visible, and a line is wider than the box, or letters are above or below it, by more than a rounding.
		bool sticks_out = false;
		// Characters of the text no font of the chain has a glyph for, each time one comes, and the first different ones (0: no more).
		std::uint32_t missing_glyphs = 0;
		std::array<char32_t, 4> missing_examples{};
	};

	// Lays out text from the shaper's output (EPIC-68 section 4.4): UTF-8 with one U+FFFD per maximal invalid subpart
	// (the Unicode recommendation: a cut-off sequence is one, every byte that cannot start or continue one is one),
	// control characters other than \n and \t dropped, \t to the next multiple of four spaces, wrapping by word or
	// character, no breaks at U+00A0, U+202F, U+2011, a soft hyphen U+00AD that shows a hyphen only where a word wrap
	// breaks there (character wrapping cuts anywhere and draws none), an ellipsis, a line limit, alignment. A text
	// ending in \n has an empty last line; lines dropped by the limit that draw nothing do not truncate the text.
	// Pure: no GL, no ECS, no font file, no atlas, so a glyph missing from the atlas moves nothing. Temporary buffers
	// come from `scratch` (the frame allocator in a frame); the result owns its memory.
	SNK_API glyph_run layout_text(const text_layout_params& params, const text_shaper_interface& shaper,
		std::pmr::memory_resource* scratch);
}
