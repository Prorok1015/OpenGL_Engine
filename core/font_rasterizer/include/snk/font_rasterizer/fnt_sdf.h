#pragma once
#include "fnt_api.h"
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

namespace fnt
{
	// The range FreeType 2.13 accepts for the SDF spread (MIN_SPREAD, MAX_SPREAD in src/sdf/ftsdfcommon.h).
	inline constexpr std::int32_t sdf_min_spread_px = 2;
	inline constexpr std::int32_t sdf_max_spread_px = 32;
	// Bounds of the other settings; the font bytes are untrusted, the settings are the only size a caller controls.
	inline constexpr std::uint32_t sdf_max_em_px = 1024;
	inline constexpr std::uint32_t sdf_max_bitmap_limit_px = 16384;
	inline constexpr std::uint32_t sdf_max_outline_points_limit = 65535;
	// FreeType reads the bits above the low 16 of a face index as a named instance of a variable font.
	inline constexpr std::uint32_t sdf_max_face_index = 0xFFFF;

	struct sdf_settings
	{
		// The one em size the SDF is made at (EPIC-68 section 4.2), 1..sdf_max_em_px.
		std::uint32_t em_px = 48;
		// Distance in px at which the field saturates; also the empty border on each side of a bitmap.
		std::int32_t spread_px = 6;
		// The face of a collection, 0..sdf_max_face_index.
		std::uint32_t face_index = 0;
		// A glyph whose bitmap would be wider or taller fails alone (default: an atlas page), 1..sdf_max_bitmap_limit_px.
		std::uint32_t max_bitmap_px = 2048;
		// The SDF renderer's time grows with bitmap area x edges: this cap and max_bitmap_px bound it for an untrusted
		// font. A glyph with more points or contours fails alone; 1..sdf_max_outline_points_limit.
		std::uint32_t max_outline_points = 4096;
	};

	// One glyph of rasterize_sdf: an R8 distance field, 128 on the outline, more inside, less outside.
	struct sdf_glyph
	{
		std::uint32_t glyph = 0;
		bool ok = false;
		// Why the glyph failed; empty when ok.
		std::string error;
		// 0x0 for a glyph that draws nothing (a space).
		std::int32_t width = 0;
		std::int32_t height = 0;
		// The bitmap's top-left corner from the pen, px: right and up (FreeType's bitmap_left and bitmap_top).
		std::int32_t left = 0;
		std::int32_t top = 0;
		// width * height bytes, rows top-down, no padding.
		std::vector<std::uint8_t> pixels;
	};

	// Rasterizes `glyphs` (glyph indices) of the font in `font_bytes`, one entry per glyph in order. A glyph FreeType
	// cannot make fails alone; bytes that are not a font or settings out of range fail every entry. Uses a FreeType
	// library and face of its own for the call and no global state, so calls may run on any threads at once, over
	// the same bytes too.
	[[nodiscard]] SNK_FONT_RASTERIZER_API std::vector<sdf_glyph> rasterize_sdf(std::span<const std::byte> font_bytes,
		std::span<const std::uint32_t> glyphs, const sdf_settings& settings);

	// The glyph index of `codepoint` in a face of `font_bytes` by its cmap; 0 (.notdef) when it has none, the bytes are
	// not a font or face_index is above sdf_max_face_index. One FreeType library for the call, like rasterize_sdf.
	[[nodiscard]] SNK_FONT_RASTERIZER_API std::uint32_t glyph_index(std::span<const std::byte> font_bytes, char32_t codepoint,
		std::uint32_t face_index = 0);
}
