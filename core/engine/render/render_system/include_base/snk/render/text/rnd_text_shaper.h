#pragma once

#include <snk/model_codec/res_tag.h>

#include <cstdint>
#include <memory_resource>
#include <span>
#include <string_view>
#include <vector>

#include <glm/vec2.hpp>

namespace rnd
{
	// One glyph of a shaped run (EPIC-68 section 4.4). Lengths are in em of the glyph's own font: the fonts of a chain
	// have their own units_per_em, so the layout adds them without converting.
	struct shaped_glyph
	{
		// Index in shape_params::font_chain.
		std::uint16_t font_index = 0;
		std::uint32_t glyph_index = 0;
		float advance = 0.0f;
		// y up, as fonts measure it.
		glm::vec2 offset{ 0.0f };
		// Byte index of the first source character in the UTF-8 given to shape(). Glyphs of one cluster (a base and its
		// combining marks, a ligature) share it and are never split by a line break.
		std::uint32_t cluster = 0;
		// A break before this glyph changes how its neighbours are shaped: the layout shapes both parts again.
		bool unsafe_to_break = false;
	};

	enum class shape_status : std::uint8_t
	{
		ok,
		// A font of the chain (the fallback ones included) is still loading.
		not_ready,
	};

	struct shape_params
	{
		// The font and its fallbacks, in order. Script, language and direction join when a shaper needs them (v1: Latin
		// and Cyrillic, left to right, logical order).
		std::span<const res::tag> font_chain;
	};

	// In em of the chain's first font, all >= 0: ascent above the baseline, descent below it.
	struct font_line_metrics
	{
		float ascent = 0.0f;
		float descent = 0.0f;
		float line_gap = 0.0f;
	};

	// The box of a glyph in em of its font, y up: bearing is its top-left corner from the pen position on the baseline.
	// A glyph that draws nothing (a space) has a zero extent.
	struct glyph_box
	{
		glm::vec2 bearing{ 0.0f };
		glm::vec2 extent{ 0.0f };
	};

	// Text to glyphs. The layout works on its output only and never sees a font file, FreeType or the atlas, so a
	// HarfBuzz shaper replaces the v1 one without changes to the layout (US-68-M). It reads immutable font data and
	// may be called from any thread.
	class text_shaper_interface
	{
	public:
		virtual ~text_shaper_interface() = default;
		// Appends the glyphs of `utf8` in logical order to `out`, the caller's buffer.
		virtual shape_status shape(std::string_view utf8, const shape_params& params,
			std::pmr::vector<shaped_glyph>& out) const = 0;
		virtual shape_status line_metrics(const shape_params& params, font_line_metrics& out) const = 0;
		virtual glyph_box box(const shape_params& params, std::uint16_t font_index,
			std::uint32_t glyph_index) const = 0;
	};
}
