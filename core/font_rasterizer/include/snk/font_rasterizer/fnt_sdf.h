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
	// Ceilings of the other settings; the font bytes are untrusted, the settings are the only sizes a caller controls.
	inline constexpr std::uint32_t sdf_max_em_px = 256;
	// An atlas page.
	inline constexpr std::uint32_t sdf_max_bitmap_limit_px = 2048;
	inline constexpr std::uint32_t sdf_max_outline_points_limit = 8192;
	inline constexpr std::uint32_t sdf_max_contours_limit = 8192;
	// FreeType reads the bits above the low 16 of a face index as a named instance of a variable font.
	inline constexpr std::uint32_t sdf_max_face_index = 0xFFFF;

	// Fixed budgets of one glyph, checked before FreeType renders it; a glyph over one fails alone.
	// FreeType bounds neither the depth nor the size of a composite glyph's tree (only a cycle is refused), so a
	// glyph that references another twice, level after level, would take 2^levels loads.
	inline constexpr std::uint32_t sdf_max_composite_depth = 8;
	inline constexpr std::uint32_t sdf_max_composite_glyphs = 256;
	// Bytes the SDF renderer holds at once for the glyph.
	inline constexpr std::uint64_t sdf_memory_budget_bytes = 64ull * 1024 * 1024;
	// Distance evaluations: the renderer visits, for each line segment of the flattened outline, its box grown by the
	// spread, so its time is the sum of those areas in px.
	inline constexpr double sdf_work_budget_px = 3.2e7;

	struct sdf_settings
	{
		// The one em size the SDF is made at (EPIC-68 section 4.2), 1..sdf_max_em_px.
		std::uint32_t em_px = 48;
		// Distance in px at which the field saturates; also the empty border on each side of a bitmap.
		std::int32_t spread_px = 6;
		// The face of a collection, 0..sdf_max_face_index.
		std::uint32_t face_index = 0;
		// A glyph whose bitmap would be wider or taller fails alone, 1..sdf_max_bitmap_limit_px.
		std::uint32_t max_bitmap_px = 256;
		// The SDF renderer's time grows with bitmap area x edges: these caps, max_bitmap_px and the budgets above bound
		// it for an untrusted font. A glyph with more points (composites: of all its parts) or contours fails alone.
		std::uint32_t max_outline_points = 4096;
		std::uint32_t max_contours = 256;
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
	// cannot make or over a cap or budget fails alone; bytes that are not a font or settings out of range fail every
	// entry. Uses a FreeType library and face of its own for the call and no global state, so calls may run on any
	// threads at once, over the same bytes too. FreeType's memory for a composite grows with the file before the part
	// cap refuses it, so the caller bounds the file's size (the font adapter's k_max_font_file_bytes, #1693).
	[[nodiscard]] SNK_FONT_RASTERIZER_API std::vector<sdf_glyph> rasterize_sdf(std::span<const std::byte> font_bytes,
		std::span<const std::uint32_t> glyphs, const sdf_settings& settings);

	// The glyph index of each codepoint in a face of `font_bytes` by its cmap, in order; 0 (.notdef) for a codepoint it
	// has none for, and for all when the bytes are not a font or face_index is above sdf_max_face_index. One FreeType
	// library and face for the call, like rasterize_sdf.
	[[nodiscard]] SNK_FONT_RASTERIZER_API std::vector<std::uint32_t> glyph_indices(std::span<const std::byte> font_bytes,
		std::span<const char32_t> codepoints, std::uint32_t face_index = 0);

	[[nodiscard]] inline std::uint32_t glyph_index(std::span<const std::byte> font_bytes, char32_t codepoint,
		std::uint32_t face_index = 0)
	{
		const char32_t codepoints[1]{ codepoint };
		return glyph_indices(font_bytes, codepoints, face_index).front();
	}
}
