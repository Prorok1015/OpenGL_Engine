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
	// The metrics of a whole font (rnd::font_metrics_table, EPIC-68 section 4.1) read from the bytes of a font file: the face number
	// `face_index`, every glyph in font units (no scaling, no hinting), the whole Unicode charmap, and the non-zero kerning pairs
	// of the codepoints of `charset` (the font's own glyphs only). No value when the bytes are not a scalable font FreeType can open,
	// `face_index` is past the faces of the file, the font has no Unicode charmap, or the font has more than
	// rnd::k_max_charset_codepoints of the charset's codepoints (a font.desc never gets there: check_font_desc refuses it). Uses a FreeType library of its own for the call, so it may run on any thread.
	[[nodiscard]] SNK_FONT_RASTERIZER_API std::optional<rnd::font_metrics_table> build_font_metrics(std::span<const std::byte> bytes,
		std::uint32_t face_index, std::span<const rnd::codepoint_range> charset);
}
