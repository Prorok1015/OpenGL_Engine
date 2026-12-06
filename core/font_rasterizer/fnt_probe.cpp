#include <snk/font_rasterizer/fnt_probe.h>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_TRUETYPE_TABLES_H

namespace
{
	struct library_guard
	{
		FT_Library library = nullptr;
		~library_guard()
		{
			if (library) FT_Done_FreeType(library);
		}
	};

	struct face_guard
	{
		FT_Face face = nullptr;
		~face_guard()
		{
			if (face) FT_Done_Face(face);
		}
	};

	bool has_table(FT_Face face, FT_ULong tag)
	{
		FT_ULong length = 0;
		return FT_Load_Sfnt_Table(face, tag, 0, nullptr, &length) == 0 && length > 0;
	}
}

std::optional<fnt::font_probe> fnt::probe_font(std::span<const std::byte> bytes)
{
	if (bytes.empty()) {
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
