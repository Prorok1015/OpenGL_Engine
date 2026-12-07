#pragma once
#include <snk/model_codec/res_tag.h>
#include <snk/render/text/rnd_codepoint_range.h>
#include <snk/render/text/rnd_font_chain.h>
#include <cstddef>
#include <span>
#include <string>
#include <vector>

namespace edt
{
	// What the `charset` of a font.desc asks for and the font and its fallbacks have no glyph for (EPIC-68, #1658).
	struct font_charset_report
	{
		// The codepoints the charset names.
		std::size_t requested = 0;
		// The ones no font of the chain has a glyph for, as runs.
		std::vector<rnd::codepoint_range> missing;
		std::size_t missing_count = 0;
		// The fonts the glyphs were looked for in, the head first.
		std::vector<res::tag> chain;
		// The chain is cut (a cycle, a font that is not loaded, a chain too long): `missing` may name a glyph a font past the cut has.
		bool chain_cut = false;
		std::vector<std::string> chain_problems;
	};

	// The charset of the chain's head against the glyphs of the whole chain; empty (nothing requested) for a chain with no font.
	font_charset_report font_charset_report_of(const rnd::font_chain& chain);
	// The same for `head` with its chain walked through `lookup`.
	font_charset_report font_charset_report_of(const res::tag& head, const rnd::font_lookup& lookup);

	// "U+0410-042F, U+0451", at most `max_runs` runs, then ", ... N more".
	std::string codepoint_ranges_text(std::span<const rnd::codepoint_range> ranges, std::size_t max_runs = 8);
}
