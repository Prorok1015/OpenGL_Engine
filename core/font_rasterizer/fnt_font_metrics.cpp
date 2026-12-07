#include <snk/font_rasterizer/fnt_font_metrics.h>
#include "fnt_gpos_screen.h"

#include <ft2build.h>
#include FT_FREETYPE_H

#include <algorithm>
#include <limits>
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

	template<class Narrow, class Wide>
	Narrow clamped(Wide value)
	{
		return static_cast<Narrow>(std::clamp<Wide>(value, static_cast<Wide>(std::numeric_limits<Narrow>::min()),
			static_cast<Wide>(std::numeric_limits<Narrow>::max())));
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
	if (bytes.empty() || bytes.size() > static_cast<std::size_t>(std::numeric_limits<FT_Long>::max())) {
		return std::nullopt;
	}
	const auto screening = fnt::screen_gpos(bytes, face_index);
	if (!screening) {
		return std::nullopt;
	}
	const std::span<const std::byte> readable = screening->patched ? std::span<const std::byte>(*screening->patched) : bytes;
	library_guard library;
	if (FT_Init_FreeType(&library.library) != 0) {
		return std::nullopt;
	}
	face_guard face;
	if (face_index > static_cast<std::uint32_t>(std::numeric_limits<FT_Long>::max())
		|| FT_New_Memory_Face(library.library, reinterpret_cast<const FT_Byte*>(readable.data()), static_cast<FT_Long>(readable.size()),
			static_cast<FT_Long>(face_index), &face.face) != 0) {
		return std::nullopt;
	}
	FT_Face ft = face.face;
	if (!FT_IS_SCALABLE(ft) || ft->units_per_EM == 0 || FT_Select_Charmap(ft, FT_ENCODING_UNICODE) != 0) {
		return std::nullopt;
	}

	rnd::font_metrics_table table;
	table.kerning_left_out = screening->hidden;
	table.units_per_em = ft->units_per_EM;
	table.ascent = clamped<std::int16_t, long>(ft->ascender);
	table.descent = clamped<std::int16_t, long>(ft->descender);
	table.line_gap = clamped<std::int16_t, long>(ft->height - (ft->ascender - ft->descender));

	table.glyphs.resize(static_cast<std::size_t>(ft->num_glyphs));
	for (FT_Long index = 0; index < ft->num_glyphs; ++index) {
		if (FT_Load_Glyph(ft, static_cast<FT_UInt>(index), FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING) != 0) {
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

	if (FT_HAS_KERNING(ft)) {
		const auto glyphs = charset_glyphs(table, charset);
		if (!glyphs) {
			return std::nullopt;
		}
		for (const std::uint32_t left : *glyphs) {
			for (const std::uint32_t right : *glyphs) {
				FT_Vector delta{};
				if (FT_Get_Kerning(ft, left, right, FT_KERNING_UNSCALED, &delta) == 0 && delta.x != 0) {
					table.kerning.push_back({ left, right, clamped<std::int16_t, long>(delta.x) });
				}
			}
		}
	}
	return table;
}
