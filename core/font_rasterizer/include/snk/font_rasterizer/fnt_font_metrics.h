#pragma once
#include "fnt_api.h"
#include <snk/render/text/rnd_codepoint_range.h>
#include <snk/render/text/rnd_font_metrics.h>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace fnt
{
	// The largest font file read: more is refused (no value here, a load error in the font adapter). The shipped Noto Sans files are 0.5 MB.
	inline constexpr std::size_t k_max_font_file_bytes = 64ull * 1024 * 1024;

	// The metrics of a whole font (rnd::font_metrics_table, EPIC-68 section 4.1) read from the bytes of a font file: the face number
	// `face_index`, every glyph in font units (no scaling, no hinting), the whole Unicode charmap, and the non-zero kerning pairs
	// of the codepoints of `charset` (the font's own glyphs only), read from its `kern` or GPOS table by fnt::read_kerning (FreeType's
	// own GPOS kerning is off); `kerning_left_out` of the table says a damaged or oversized kerning table was not used. No value when the bytes are empty or longer than k_max_font_file_bytes, are not a scalable font FreeType can open,
	// `face_index` is past the faces of the file or above 0xFFFF, the font has no Unicode charmap, or the font has more than
	// rnd::k_max_charset_codepoints of the charset's codepoints (a font.desc never gets there: check_font_desc refuses it). Uses a FreeType library of its own for the call, so it may run on any thread.
	[[nodiscard]] SNK_FONT_RASTERIZER_API std::optional<rnd::font_metrics_table> build_font_metrics(std::span<const std::byte> bytes,
		std::uint32_t face_index, std::span<const rnd::codepoint_range> charset);
}
