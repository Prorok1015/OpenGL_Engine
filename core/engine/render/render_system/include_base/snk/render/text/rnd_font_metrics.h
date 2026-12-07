#pragma once

#include <algorithm>
#include <cstdint>
#include <utility>
#include <vector>

namespace rnd
{
	// One glyph in font units, read without scaling or hinting (FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING).
	struct glyph_metrics
	{
		std::uint16_t advance = 0;
		std::int16_t bearing_x = 0;
		// Top of the glyph box above the baseline (FreeType horiBearingY).
		std::int16_t bearing_y = 0;
		// The glyph box; 0 for a glyph that draws nothing (a space).
		std::uint16_t width = 0;
		std::uint16_t height = 0;
	};

	struct cmap_entry
	{
		char32_t codepoint = 0;
		std::uint32_t glyph = 0;
	};

	struct kerning_pair
	{
		std::uint32_t left = 0;
		std::uint32_t right = 0;
		std::int16_t value = 0;
	};

	// The metrics of a whole font (EPIC-68 section 4.1), in font units. The font adapter builds it once (US-68-C,
	// #1652); after that it is only read, from any thread: by the shaper, the layout and the atlas, never via FreeType.
	struct font_metrics_table
	{
		std::uint16_t units_per_em = 0;
		// From the face: ascender (> 0), descender (< 0, as in the font), line_gap = height - (ascender - descender).
		std::int16_t ascent = 0;
		std::int16_t descent = 0;
		std::int16_t line_gap = 0;
		// By glyph index, every glyph of the font.
		std::vector<glyph_metrics> glyphs;
		// The whole Unicode charmap, sorted by codepoint, no duplicates; a codepoint without a glyph is absent.
		std::vector<cmap_entry> cmap;
		// Non-zero pairs of the charset codepoints only, sorted by (left, right).
		std::vector<kerning_pair> kerning;
		// The font has a GPOS table that is damaged or too large to read safely: kerning of this font is left out (empty or from its `kern` table).
		bool kerning_left_out = false;

		// 0 (.notdef) for a codepoint the font has no glyph for.
		std::uint32_t glyph_of(char32_t codepoint) const noexcept
		{
			const auto it = std::ranges::lower_bound(cmap, codepoint, {}, &cmap_entry::codepoint);
			return it != cmap.end() && it->codepoint == codepoint ? it->glyph : 0;
		}

		// nullptr for an index past the font's glyphs.
		const glyph_metrics* glyph(std::uint32_t index) const noexcept
		{
			return index < glyphs.size() ? &glyphs[index] : nullptr;
		}

		// 0 for a pair without kerning.
		std::int16_t kerning_of(std::uint32_t left, std::uint32_t right) const noexcept
		{
			const auto it = std::ranges::lower_bound(kerning, std::pair{ left, right }, {},
				[](const kerning_pair& pair) { return std::pair{ pair.left, pair.right }; });
			return it != kerning.end() && it->left == left && it->right == right ? it->value : 0;
		}
	};
}
