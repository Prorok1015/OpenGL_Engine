#include <snk/font_rasterizer/fnt_probe.h>

#include "fnt_freetype_common.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_TRUETYPE_TABLES_H

// What snk_ftoption.h and snk_ftmodule.h (ftconfig/) promise, checked where FreeType is used: a FreeType that took its own
// ftoption.h or another version would have no GPOS kerning, or a zlib the licence notice does not name.
#ifndef TT_CONFIG_OPTION_GPOS_KERNING
#error "snk_ftoption.h was not used: TT_CONFIG_OPTION_GPOS_KERNING is off"
#endif
#ifdef FT_CONFIG_OPTION_USE_ZLIB
#error "snk_ftoption.h was not used: FreeType is built with zlib"
#endif
static_assert(FREETYPE_MAJOR == 2 && FREETYPE_MINOR == 13 && FREETYPE_PATCH == 3,
	"FreeType was updated: check ftconfig/snk_ftoption.h and snk_ftmodule.h against its ftoption.h and ftmodule.h, and THIRD_PARTY_NOTICES.md");

namespace
{
	using fnt::detail::face_guard;
	using fnt::detail::library_guard;

	bool has_table(FT_Face face, FT_ULong tag)
	{
		FT_ULong length = 0;
		return FT_Load_Sfnt_Table(face, tag, 0, nullptr, &length) == 0 && length > 0;
	}
}

std::optional<fnt::font_probe> fnt::probe_font(std::span<const std::byte> bytes)
{
	if (!detail::memory_face_bytes_ok(bytes)) {
		return std::nullopt;
	}
	library_guard library;
	if (FT_Init_FreeType(&library.library) != 0) {
		return std::nullopt;
	}
	face_guard face;
	if (FT_New_Memory_Face(library.library, reinterpret_cast<const FT_Byte*>(bytes.data()), static_cast<FT_Long>(bytes.size()), 0, &face.face) != 0) {
		return std::nullopt;
	}
	font_probe probe;
	if (face.face->family_name != nullptr) {
		probe.family = face.face->family_name;
	}
	probe.glyph_count = static_cast<std::uint32_t>(face.face->num_glyphs);
	probe.units_per_em = static_cast<std::uint16_t>(face.face->units_per_EM);
	probe.has_kern_table = has_table(face.face, FT_MAKE_TAG('k', 'e', 'r', 'n'));
	probe.has_gpos_table = has_table(face.face, FT_MAKE_TAG('G', 'P', 'O', 'S'));
	probe.reports_kerning = FT_HAS_KERNING(face.face);
	return probe;
}
