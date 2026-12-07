#include <snk/font_rasterizer/fnt_sdf.h>

#include "fnt_freetype_common.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MODULE_H
#include FT_OUTLINE_H

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace
{
	using fnt::detail::error_text;
	using fnt::detail::face_guard;
	using fnt::detail::library_guard;

	std::string settings_error(const fnt::sdf_settings& settings)
	{
		if (settings.em_px == 0 || settings.em_px > fnt::sdf_max_em_px) {
			return "em_px " + std::to_string(settings.em_px) + " is outside 1.." + std::to_string(fnt::sdf_max_em_px);
		}
		if (settings.spread_px < fnt::sdf_min_spread_px || settings.spread_px > fnt::sdf_max_spread_px) {
			return "spread_px " + std::to_string(settings.spread_px) + " is outside " + std::to_string(fnt::sdf_min_spread_px) + ".." +
				std::to_string(fnt::sdf_max_spread_px);
		}
		if (settings.max_bitmap_px == 0 || settings.max_bitmap_px > fnt::sdf_max_bitmap_limit_px) {
			return "max_bitmap_px " + std::to_string(settings.max_bitmap_px) + " is outside 1.." +
				std::to_string(fnt::sdf_max_bitmap_limit_px);
		}
		if (settings.max_outline_points == 0 || settings.max_outline_points > fnt::sdf_max_outline_points_limit) {
			return "max_outline_points " + std::to_string(settings.max_outline_points) + " is outside 1.." +
				std::to_string(fnt::sdf_max_outline_points_limit);
		}
		if (settings.face_index > fnt::sdf_max_face_index) {
			return "face_index " + std::to_string(settings.face_index) + " is above " + std::to_string(fnt::sdf_max_face_index) +
				" (the high bits would name an instance of a variable font)";
		}
		return {};
	}

	void fail_all(std::vector<fnt::sdf_glyph>& glyphs, const std::string& message)
	{
		for (fnt::sdf_glyph& glyph : glyphs) {
			glyph.ok = false;
			glyph.error = message;
		}
	}

	void fail(fnt::sdf_glyph& glyph, std::string message)
	{
		glyph.ok = false;
		glyph.error = std::move(message);
	}

	void empty_glyph(fnt::sdf_glyph& glyph)
	{
		glyph.ok = true;
		glyph.width = glyph.height = glyph.left = glyph.top = 0;
		glyph.pixels.clear();
	}

	// The smallest bitmap the SDF renderer could make of the outline (its cbox in whole px plus the spread on both
	// sides): over the limit means over it for sure, checked before FreeType allocates the bitmap.
	bool surely_too_large(const FT_Outline& outline, std::int32_t spread, std::uint32_t limit)
	{
		FT_BBox box{};
		FT_Outline_Get_CBox(&outline, &box);
		const double width = (static_cast<double>(box.xMax) - static_cast<double>(box.xMin)) / 64.0;
		const double height = (static_cast<double>(box.yMax) - static_cast<double>(box.yMin)) / 64.0;
		const double padding = 2.0 * spread;
		return width + padding > limit + 1.0 || height + padding > limit + 1.0;
	}

	void rasterize_one(FT_Face face, const fnt::sdf_settings& settings, fnt::sdf_glyph& out)
	{
		const std::int32_t spread = settings.spread_px;
		const std::uint32_t limit = settings.max_bitmap_px;
		if (out.glyph >= static_cast<std::uint64_t>(face->num_glyphs)) {
			fail(out, "glyph " + std::to_string(out.glyph) + " is not in the font (" + std::to_string(face->num_glyphs) + " glyphs)");
			return;
		}
		// No hinting: the one SDF size is scaled to every text size, so snapping the outline to the 48 px grid would only
		// distort it, and the TrueType bytecode of an untrusted font is not run at all. No bitmap: an embedded bitmap
		// strike would go to the bitmap SDF renderer instead of the outline one.
		FT_Error error = FT_Load_Glyph(face, out.glyph, FT_LOAD_DEFAULT | FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP);
		if (error != 0) {
			fail(out, "FT_Load_Glyph: " + error_text(error));
			return;
		}
		const FT_GlyphSlot slot = face->glyph;
		if (slot->format != FT_GLYPH_FORMAT_OUTLINE) {
			fail(out, "glyph " + std::to_string(out.glyph) + " is not an outline");
			return;
		}
		const std::uint32_t max_points = settings.max_outline_points;
		if (slot->outline.n_points > 0 && static_cast<std::uint32_t>(slot->outline.n_points) > max_points) {
			fail(out, "outline has " + std::to_string(slot->outline.n_points) + " points, more than " + std::to_string(max_points));
			return;
		}
		if (slot->outline.n_contours > 0 && static_cast<std::uint32_t>(slot->outline.n_contours) > max_points) {
			fail(out, "outline has " + std::to_string(slot->outline.n_contours) + " contours, more than " + std::to_string(max_points));
			return;
		}
		if (slot->outline.n_points <= 0 || slot->outline.n_contours <= 0) {
			empty_glyph(out);
			return;
		}
		if (surely_too_large(slot->outline, spread, limit)) {
			fail(out, "glyph " + std::to_string(out.glyph) + " is larger than " + std::to_string(limit) + " px");
			return;
		}
		error = FT_Render_Glyph(slot, FT_RENDER_MODE_SDF);
		if (error != 0) {
			fail(out, "FT_Render_Glyph: " + error_text(error));
			return;
		}
		const FT_Bitmap& bitmap = slot->bitmap;
		if (bitmap.width == 0 || bitmap.rows == 0) {
			empty_glyph(out);
			return;
		}
		if (bitmap.width > limit || bitmap.rows > limit) {
			fail(out, "glyph " + std::to_string(out.glyph) + " is " + std::to_string(bitmap.width) + "x" + std::to_string(bitmap.rows) +
				" px, larger than " + std::to_string(limit));
			return;
		}
		const std::int64_t pitch = bitmap.pitch;
		const std::int64_t row_bytes = pitch < 0 ? -pitch : pitch;
		if (bitmap.pixel_mode != FT_PIXEL_MODE_GRAY || bitmap.buffer == nullptr || row_bytes < static_cast<std::int64_t>(bitmap.width)) {
			fail(out, "glyph " + std::to_string(out.glyph) + ": the SDF renderer gave no 8-bit bitmap");
			return;
		}
		out.ok = true;
		out.error.clear();
		out.width = static_cast<std::int32_t>(bitmap.width);
		out.height = static_cast<std::int32_t>(bitmap.rows);
		out.left = slot->bitmap_left;
		out.top = slot->bitmap_top;
		out.pixels.resize(static_cast<std::size_t>(bitmap.width) * bitmap.rows);
		// A negative pitch is an upward flow: `buffer` is then the bottom row (as FT_Bitmap_Convert reads it).
		const unsigned char* top_row = bitmap.buffer + (pitch < 0 ? row_bytes * (static_cast<std::int64_t>(bitmap.rows) - 1) : 0);
		for (unsigned int row = 0; row < bitmap.rows; ++row) {
			const unsigned char* source = top_row + pitch * static_cast<std::int64_t>(row);
			std::uint8_t* target = out.pixels.data() + static_cast<std::size_t>(row) * bitmap.width;
			for (unsigned int column = 0; column < bitmap.width; ++column) {
				target[column] = source[column];
			}
		}
	}
}

std::vector<fnt::sdf_glyph> fnt::rasterize_sdf(std::span<const std::byte> font_bytes, std::span<const std::uint32_t> glyphs,
	const sdf_settings& settings)
{
	std::vector<sdf_glyph> result(glyphs.size());
	for (std::size_t i = 0; i < glyphs.size(); ++i) {
		result[i].glyph = glyphs[i];
	}
	if (result.empty()) {
		return result;
	}
	if (std::string problem = settings_error(settings); !problem.empty()) {
		fail_all(result, problem);
		return result;
	}
	if (!detail::memory_face_bytes_ok(font_bytes)) {
		fail_all(result, "not a font: " + std::to_string(font_bytes.size()) + " bytes");
		return result;
	}
	library_guard library;
	if (const FT_Error error = FT_Init_FreeType(&library.library); error != 0) {
		fail_all(result, "FT_Init_FreeType: " + error_text(error));
		return result;
	}
	// The spread belongs to the library, not the face: a library per call lets calls with other spreads run at once.
	const FT_Int spread = settings.spread_px;
	for (const char* renderer : { "sdf", "bsdf" }) {
		if (const FT_Error error = FT_Property_Set(library.library, renderer, "spread", &spread); error != 0) {
			fail_all(result, std::string("FT_Property_Set(") + renderer + ", spread): " + error_text(error));
			return result;
		}
	}
	face_guard face;
	if (const FT_Error error = FT_New_Memory_Face(library.library, reinterpret_cast<const FT_Byte*>(font_bytes.data()),
			static_cast<FT_Long>(font_bytes.size()), static_cast<FT_Long>(settings.face_index), &face.face);
		error != 0) {
		fail_all(result, "not a font FreeType can open: " + error_text(error));
		return result;
	}
	if (!FT_IS_SCALABLE(face.face)) {
		fail_all(result, "the font has no outlines");
		return result;
	}
	if (const FT_Error error = FT_Set_Pixel_Sizes(face.face, 0, settings.em_px); error != 0) {
		fail_all(result, "FT_Set_Pixel_Sizes: " + error_text(error));
		return result;
	}
	for (sdf_glyph& glyph : result) {
		rasterize_one(face.face, settings, glyph);
	}
	return result;
}

std::uint32_t fnt::glyph_index(std::span<const std::byte> font_bytes, char32_t codepoint, std::uint32_t face_index)
{
	if (face_index > sdf_max_face_index || !detail::memory_face_bytes_ok(font_bytes)) {
		return 0;
	}
	library_guard library;
	if (FT_Init_FreeType(&library.library) != 0) {
		return 0;
	}
	face_guard face;
	if (FT_New_Memory_Face(library.library, reinterpret_cast<const FT_Byte*>(font_bytes.data()), static_cast<FT_Long>(font_bytes.size()),
			static_cast<FT_Long>(face_index), &face.face) != 0) {
		return 0;
	}
	return static_cast<std::uint32_t>(FT_Get_Char_Index(face.face, static_cast<FT_ULong>(codepoint)));
}
