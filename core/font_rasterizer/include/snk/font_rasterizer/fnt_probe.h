#pragma once
#include "fnt_api.h"
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>

namespace fnt
{
	// What FreeType says of a font file; the first thing the library does with one (EPIC-68, #1651).
	struct font_probe
	{
		std::string family;
		std::uint32_t glyph_count = 0;
		std::uint16_t units_per_em = 0;
		// The tables of the file: pair kerning of a font is in `kern` (old fonts) or in GPOS.
		bool has_kern_table = false;
		bool has_gpos_table = false;
		// FT_HAS_KERNING of the face: FreeType can answer FT_Get_Kerning for it: from a `kern` table only, its own GPOS kerning is off (snk_ftoption.h); fnt::read_kerning reads GPOS.
		bool reports_kerning = false;
	};

	// The first face of `bytes` as FreeType reads it; no value when it is not a font FreeType can open (also for no bytes).
	// Uses a FreeType library of its own for the call, so it may run on any thread.
	[[nodiscard]] SNK_FONT_RASTERIZER_API std::optional<font_probe> probe_font(std::span<const std::byte> bytes);
}
