#pragma once
#include "fnt_api.h"
#include <snk/render/text/rnd_font_metrics.h>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace fnt
{
	// What one pass over the kerning tables of a font gave.
	struct kerning_read
	{
		// Non-zero pairs of the given glyphs, sorted by (left, right).
		std::vector<rnd::kerning_pair> pairs;
		// A table is damaged (an offset, count or class outside its table, a lookup that is not there) or asks for more work than any
		// real font does: no pairs at all are returned, the font is used without kerning.
		bool left_out = false;
	};

	// Upper bound of the output: non-zero pairs. A real font has about ten thousand of them for the charset of a font.desc (Noto Sans:
	// 11k); more is a table built to fill memory (about 3 MB at the bound).
	inline constexpr std::size_t k_max_kerning_pairs = 262144;

	// Upper bound of the work of one read: every lookup, subtable, pair record and class lookup is a step. A real font needs a few
	// ten thousand; the bound only stops a table that is built to take long.
	inline constexpr std::uint64_t k_max_kerning_steps = 64ull * 1024 * 1024;

	// Kerning read from the bytes of the `kern` table (format 0, horizontal; used when it has such a subtable) or else the `GPOS`
	// table (the `kern` feature of every script: PairPos lookups of format 1 and 2, also behind Extension lookups, x advance only),
	// either one empty when the font has none. FreeType's own GPOS kerning is off: it follows the offsets of the file unchecked.
	// Every offset and count is checked against its table. `glyphs`: sorted glyph indices without repeats, at most
	// rnd::k_max_charset_codepoints, the pairs are asked for among them only; `glyph_count`: glyphs of the font (up to 65536, a glyph
	// index is 16 bits), a glyph of `glyphs` or of a table past it is ignored.
	//
	// Where this differs from the OpenType specification, to give what FreeType's kerning gave (the Noto Sans values in the tests):
	// the first subtable that has a pair settles it (the values of the lookups of the `kern` feature are not added up); a right glyph of
	// class 0 in a class pair is skipped, not read as the class 0 column; a left glyph of class 0 is read (row 0); a `kern` table with
	// no horizontal format 0 subtable is not used and the GPOS table is (FreeType does the same only for a `kern` table it can read).
	// Lookup types other than 2 and 9 and value formats other than the x advance alone are not read.
	[[nodiscard]] SNK_FONT_RASTERIZER_API kerning_read read_kerning(std::span<const std::byte> kern_table, std::span<const std::byte> gpos_table,
		std::span<const std::uint32_t> glyphs, std::uint32_t glyph_count);
}
