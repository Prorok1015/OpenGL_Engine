#include <snk/font_rasterizer/fnt_font_metrics.h>
#include <snk/font_rasterizer/fnt_kerning.h>

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_TRUETYPE_TABLES_H

#include <algorithm>
#include <limits>
#include <new>
#include <vector>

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

	// FreeType reads the bits of a face index above the lowest 16 as a named instance of a variable font; a font.desc names a face only.
	constexpr std::uint32_t k_max_face_index = 0xFFFF;

	template<class Narrow, class Wide>
	Narrow clamped(Wide value)
	{
		return static_cast<Narrow>(std::clamp<Wide>(value, static_cast<Wide>(std::numeric_limits<Narrow>::min()),
			static_cast<Wide>(std::numeric_limits<Narrow>::max())));
	}

	struct sfnt_table
	{
		std::vector<std::byte> bytes;
		// False when the directory lists the table but FreeType cannot read it from the file.
		bool readable = true;
	};

	// The bytes of a table of the face as FreeType reads them (its own bounds checks), empty when the font has none. A table longer than
	// the file or one that cannot be allocated is not readable.
	sfnt_table sfnt_table_of(FT_Face face, FT_ULong tag, std::size_t file_size)
	{
		sfnt_table table;
		FT_ULong length = 0;
		if (FT_Load_Sfnt_Table(face, tag, 0, nullptr, &length) != 0 || length == 0) {
			return table;
		}
		if (length > file_size) {
			table.readable = false;
			return table;
		}
		try {
			table.bytes.resize(length);
		} catch (const std::bad_alloc&) {
			table.readable = false;
			return table;
		}
		if (FT_Load_Sfnt_Table(face, tag, 0, reinterpret_cast<FT_Byte*>(table.bytes.data()), &length) != 0) {
			table.bytes.clear();
			table.readable = false;
		}
		return table;
	}

	// The glyph indices of the charset codepoints the font has, ascending and without repeats; nothing for more codepoints than
	// rnd::k_max_charset_codepoints (a font.desc is refused for that long before: this is the guard of a direct caller).
	std::optional<std::vector<std::uint32_t>> charset_glyphs(const rnd::font_metrics_table& table, std::span<const rnd::codepoint_range> charset)
	{
		std::vector<char32_t> codepoints;
		for (const rnd::codepoint_range& range : charset) {
			for (char32_t codepoint = range.first; codepoint <= range.last; ++codepoint) {
				if (table.glyph_of(codepoint) != 0) {
					codepoints.push_back(codepoint);
				}
				if (codepoint == std::numeric_limits<char32_t>::max()) break;
			}
		}
		std::ranges::sort(codepoints);
		codepoints.erase(std::unique(codepoints.begin(), codepoints.end()), codepoints.end());
		if (codepoints.size() > rnd::k_max_charset_codepoints) {
			return std::nullopt;
		}
		std::vector<std::uint32_t> glyphs;
		glyphs.reserve(codepoints.size());
		for (const char32_t codepoint : codepoints) {
			glyphs.push_back(table.glyph_of(codepoint));
		}
		std::ranges::sort(glyphs);
		glyphs.erase(std::unique(glyphs.begin(), glyphs.end()), glyphs.end());
		return glyphs;
	}
}

std::optional<rnd::font_metrics_table> fnt::build_font_metrics(std::span<const std::byte> bytes, std::uint32_t face_index,
	std::span<const rnd::codepoint_range> charset)
{
	if (bytes.empty() || bytes.size() > fnt::k_max_font_file_bytes) {
		return std::nullopt;
	}
	library_guard library;
	if (FT_Init_FreeType(&library.library) != 0) {
		return std::nullopt;
	}
	face_guard face;
	if (face_index > k_max_face_index
		|| FT_New_Memory_Face(library.library, reinterpret_cast<const FT_Byte*>(bytes.data()), static_cast<FT_Long>(bytes.size()),
			static_cast<FT_Long>(face_index), &face.face) != 0) {
		return std::nullopt;
	}
	FT_Face ft = face.face;
	if (!FT_IS_SCALABLE(ft) || ft->units_per_EM == 0 || FT_Select_Charmap(ft, FT_ENCODING_UNICODE) != 0) {
		return std::nullopt;
	}

	rnd::font_metrics_table table;
	table.units_per_em = ft->units_per_EM;
	table.ascent = clamped<std::int16_t, long>(ft->ascender);
	table.descent = clamped<std::int16_t, long>(ft->descender);
	table.line_gap = clamped<std::int16_t, long>(ft->height - (ft->ascender - ft->descender));

	// FT_LOAD_NO_RECURSE: FreeType 2.13.3 does not limit the depth of composite glyphs (ttgload.c loads every component again), so a chain
	// of glyphs that each name the one before twice is 2^depth loads. A composite then keeps the box of its header and the advance of hmtx.
	table.glyphs.resize(static_cast<std::size_t>(ft->num_glyphs));
	for (FT_Long index = 0; index < ft->num_glyphs; ++index) {
		if (FT_Load_Glyph(ft, static_cast<FT_UInt>(index), FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING | FT_LOAD_NO_RECURSE) != 0) {
			continue;
		}
		const FT_Glyph_Metrics& metrics = ft->glyph->metrics;
		rnd::glyph_metrics& glyph = table.glyphs[static_cast<std::size_t>(index)];
		glyph.advance = clamped<std::uint16_t, long>(metrics.horiAdvance);
		glyph.bearing_x = clamped<std::int16_t, long>(metrics.horiBearingX);
		glyph.bearing_y = clamped<std::int16_t, long>(metrics.horiBearingY);
		glyph.width = clamped<std::uint16_t, long>(metrics.width);
		glyph.height = clamped<std::uint16_t, long>(metrics.height);
	}

	table.cmap.reserve(static_cast<std::size_t>(ft->num_glyphs));
	FT_UInt glyph_index = 0;
	for (FT_ULong codepoint = FT_Get_First_Char(ft, &glyph_index); glyph_index != 0; codepoint = FT_Get_Next_Char(ft, codepoint, &glyph_index)) {
		table.cmap.push_back({ static_cast<char32_t>(codepoint), glyph_index });
	}

	const auto glyphs = charset_glyphs(table, charset);
	if (!glyphs) {
		return std::nullopt;
	}
	const sfnt_table kern = sfnt_table_of(ft, FT_MAKE_TAG('k', 'e', 'r', 'n'), bytes.size());
	const sfnt_table gpos = sfnt_table_of(ft, FT_MAKE_TAG('G', 'P', 'O', 'S'), bytes.size());
	if (!kern.readable || !gpos.readable) {
		table.kerning_left_out = true;
		return table;
	}
	fnt::kerning_read kerning = fnt::read_kerning(kern.bytes, gpos.bytes, *glyphs, static_cast<std::uint32_t>(ft->num_glyphs));
	table.kerning = std::move(kerning.pairs);
	table.kerning_left_out = kerning.left_out;
	return table;
}
