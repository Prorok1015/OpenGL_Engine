#include <snk/font_rasterizer/fnt_sdf.h>

#include "fnt_freetype_common.h"

#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MODULE_H
#include FT_OUTLINE_H

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace
{
	using fnt::detail::error_text;
	using fnt::detail::face_guard;
	using fnt::detail::library_guard;

	// Per pixel while the SDF renderer works on a glyph: the output bitmap (1 byte, ftsdfrend.c ft_sdf_render) and the
	// SDF_Signed_Distance buffer of sdf_generate_bounding_box (two FT_Int32 and an FT_Char, 12 bytes, ftsdf.c). The
	// per-contour bitmaps of sdf_generate_with_overlaps exist only with the "overlaps" property, which is kept off.
	constexpr std::uint64_t sdf_bytes_per_px = 1 + 12;

	std::string out_of_range(const char* name, std::uint64_t value, std::uint64_t low, std::uint64_t high)
	{
		return std::string(name) + " " + std::to_string(value) + " is outside " + std::to_string(low) + ".." + std::to_string(high);
	}

	std::string settings_error(const fnt::sdf_settings& settings)
	{
		if (settings.em_px == 0 || settings.em_px > fnt::sdf_max_em_px) {
			return out_of_range("em_px", settings.em_px, 1, fnt::sdf_max_em_px);
		}
		if (settings.spread_px < fnt::sdf_min_spread_px || settings.spread_px > fnt::sdf_max_spread_px) {
			return "spread_px " + std::to_string(settings.spread_px) + " is outside " + std::to_string(fnt::sdf_min_spread_px) + ".." +
				std::to_string(fnt::sdf_max_spread_px);
		}
		if (settings.max_bitmap_px == 0 || settings.max_bitmap_px > fnt::sdf_max_bitmap_limit_px) {
			return out_of_range("max_bitmap_px", settings.max_bitmap_px, 1, fnt::sdf_max_bitmap_limit_px);
		}
		if (settings.max_outline_points == 0 || settings.max_outline_points > fnt::sdf_max_outline_points_limit) {
			return out_of_range("max_outline_points", settings.max_outline_points, 1, fnt::sdf_max_outline_points_limit);
		}
		if (settings.max_contours == 0 || settings.max_contours > fnt::sdf_max_contours_limit) {
			return out_of_range("max_contours", settings.max_contours, 1, fnt::sdf_max_contours_limit);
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

	std::string too_many(const char* what, std::uint64_t count, std::uint32_t limit)
	{
		return std::string("outline has ") + std::to_string(count) + " " + what + ", more than " + std::to_string(limit);
	}

	// Walks the glyph's composite tree one level at a time (FT_LOAD_NO_RECURSE, so FreeType reads each record once and
	// never recurses), before the real load expands it: the depth, the number of parts and the points and contours of
	// all the parts are known while each is still cheap to refuse.
	std::string composite_problem(FT_Face face, std::uint32_t glyph, const fnt::sdf_settings& settings)
	{
		struct pending
		{
			FT_UInt glyph = 0;
			std::uint32_t depth = 0;
		};
		std::vector<pending> stack;
		stack.reserve(16);
		stack.push_back({ glyph, 0 });
		std::uint64_t visited = 0;
		std::uint64_t points = 0;
		std::uint64_t contours = 0;
		while (!stack.empty()) {
			const pending next = stack.back();
			stack.pop_back();
			++visited;
			if (next.depth > fnt::sdf_max_composite_depth) {
				return "composite glyph " + std::to_string(glyph) + " is nested deeper than " + std::to_string(fnt::sdf_max_composite_depth);
			}
			const FT_Error error = FT_Load_Glyph(face, next.glyph, FT_LOAD_NO_RECURSE | FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING | FT_LOAD_NO_BITMAP);
			if (error != 0) {
				return "FT_Load_Glyph(" + std::to_string(next.glyph) + "): " + error_text(error);
			}
			const FT_GlyphSlot slot = face->glyph;
			if (slot->format == FT_GLYPH_FORMAT_COMPOSITE) {
				if (visited + stack.size() + slot->num_subglyphs > fnt::sdf_max_composite_glyphs) {
					return "composite glyph " + std::to_string(glyph) + " has more than " + std::to_string(fnt::sdf_max_composite_glyphs) + " parts";
				}
				for (FT_UInt i = 0; i < slot->num_subglyphs; ++i) {
					FT_Int index = 0;
					FT_UInt flags = 0;
					FT_Int arg1 = 0;
					FT_Int arg2 = 0;
					FT_Matrix transform{};
					if (FT_Get_SubGlyph_Info(slot, i, &index, &flags, &arg1, &arg2, &transform) != 0 || index < 0) {
						return "composite glyph " + std::to_string(next.glyph) + " has an unreadable part";
					}
					stack.push_back({ static_cast<FT_UInt>(index), next.depth + 1 });
				}
			} else if (slot->format == FT_GLYPH_FORMAT_OUTLINE) {
				points += slot->outline.n_points;
				contours += slot->outline.n_contours;
				if (points > settings.max_outline_points) {
					return too_many("points", points, settings.max_outline_points);
				}
				if (contours > settings.max_contours) {
					return too_many("contours", contours, settings.max_contours);
				}
			}
		}
		return {};
	}

	// The bitmap the SDF renderer would make of the outline, an upper bound: its cbox in whole px, the spread on both
	// sides, one px for FreeType's rounding.
	struct bitmap_estimate
	{
		double width = 0.0;
		double height = 0.0;
	};

	bitmap_estimate estimate_bitmap(const FT_Outline& outline, std::int32_t spread)
	{
		FT_BBox box{};
		FT_Outline_Get_CBox(&outline, &box);
		const double padding = 2.0 * spread + 1.0;
		return { std::ceil(static_cast<double>(box.xMax) / 64.0) - std::floor(static_cast<double>(box.xMin) / 64.0) + padding,
			std::ceil(static_cast<double>(box.yMax) / 64.0) - std::floor(static_cast<double>(box.yMin) / 64.0) + padding };
	}

	// Sums what sdf_generate_bounding_box (ftsdf.c) visits: for each line segment after split_sdf_shape, its box in px
	// grown by the spread. Conics split as split_sdf_shape does (bisect until the deviation is under 1/8 px, at least 2
	// lines), cubics into 32 lines (split_sdf_cubic's most); the pieces are measured on the exact curve.
	struct work_state
	{
		FT_Vector last{};
		double grow = 0.0;
		double total = 0.0;
	};

	double segment_area(double x0, double y0, double x1, double y1, double grow)
	{
		const double width = std::ceil(std::max(x0, x1) / 64.0) - std::floor(std::min(x0, x1) / 64.0) + 1.0 + grow;
		const double height = std::ceil(std::max(y0, y1) / 64.0) - std::floor(std::min(y0, y1) / 64.0) + 1.0 + grow;
		return width * height;
	}

	int add_line(work_state& state, const FT_Vector& to)
	{
		if (state.last.x != to.x || state.last.y != to.y) {
			state.total += segment_area(static_cast<double>(state.last.x), static_cast<double>(state.last.y), static_cast<double>(to.x),
				static_cast<double>(to.y), state.grow);
		}
		state.last = to;
		// Non-zero stops FT_Outline_Decompose: the glyph is over the budget already.
		return state.total > fnt::sdf_work_budget_px ? 1 : 0;
	}

	template <int Order>
	int add_curve(work_state& state, const FT_Vector (&control)[Order + 1], std::uint64_t pieces)
	{
		double px[Order + 1];
		double py[Order + 1];
		for (int i = 0; i <= Order; ++i) {
			px[i] = static_cast<double>(control[i].x);
			py[i] = static_cast<double>(control[i].y);
		}
		double previous_x = px[0];
		double previous_y = py[0];
		for (std::uint64_t piece = 1; piece <= pieces; ++piece) {
			const double t = static_cast<double>(piece) / static_cast<double>(pieces);
			const double u = 1.0 - t;
			double x = 0.0;
			double y = 0.0;
			if constexpr (Order == 2) {
				x = u * u * px[0] + 2.0 * u * t * px[1] + t * t * px[2];
				y = u * u * py[0] + 2.0 * u * t * py[1] + t * t * py[2];
			} else {
				x = u * u * u * px[0] + 3.0 * u * u * t * px[1] + 3.0 * u * t * t * px[2] + t * t * t * px[3];
				y = u * u * u * py[0] + 3.0 * u * u * t * py[1] + 3.0 * u * t * t * py[2] + t * t * t * py[3];
			}
			state.total += segment_area(previous_x, previous_y, x, y, state.grow);
			if (state.total > fnt::sdf_work_budget_px) {
				return 1;
			}
			previous_x = x;
			previous_y = y;
		}
		state.last = control[Order];
		return 0;
	}

	int work_move_to(const FT_Vector* to, void* user)
	{
		static_cast<work_state*>(user)->last = *to;
		return 0;
	}

	int work_line_to(const FT_Vector* to, void* user)
	{
		return add_line(*static_cast<work_state*>(user), *to);
	}

	int work_conic_to(const FT_Vector* control, const FT_Vector* to, void* user)
	{
		work_state& state = *static_cast<work_state*>(user);
		const FT_Vector from = state.last;
		// sdf_conic_to draws a degenerate conic as a line.
		if ((from.x == control->x && from.y == control->y) || (control->x == to->x && control->y == to->y)) {
			return add_line(state, *to);
		}
		const std::int64_t dx = std::llabs(static_cast<std::int64_t>(to->x) + from.x - 2 * static_cast<std::int64_t>(control->x));
		const std::int64_t dy = std::llabs(static_cast<std::int64_t>(to->y) + from.y - 2 * static_cast<std::int64_t>(control->y));
		std::int64_t deviation = std::max(dx, dy);
		std::uint64_t splits = 1;
		while (deviation > 64 / 8) {
			deviation >>= 2;
			splits <<= 1;
		}
		const FT_Vector points[3]{ from, *control, *to };
		return add_curve<2>(state, points, std::max<std::uint64_t>(splits, 2));
	}

	int work_cubic_to(const FT_Vector* control1, const FT_Vector* control2, const FT_Vector* to, void* user)
	{
		work_state& state = *static_cast<work_state*>(user);
		const FT_Vector points[4]{ state.last, *control1, *control2, *to };
		return add_curve<3>(state, points, 32);
	}

	// Empty when the outline is within the work budget.
	std::string work_problem(FT_Outline& outline, std::int32_t spread)
	{
		FT_Outline_Funcs funcs{};
		funcs.move_to = work_move_to;
		funcs.line_to = work_line_to;
		funcs.conic_to = work_conic_to;
		funcs.cubic_to = work_cubic_to;
		work_state state;
		state.grow = 2.0 * spread;
		const FT_Error error = FT_Outline_Decompose(&outline, &funcs, &state);
		if (state.total > fnt::sdf_work_budget_px) {
			return "outline is over the SDF work budget (more than " + std::to_string(static_cast<std::uint64_t>(fnt::sdf_work_budget_px)) +
				" px visited)";
		}
		if (error != 0) {
			return "invalid outline: " + error_text(error);
		}
		return {};
	}

	void rasterize_one(FT_Face face, const fnt::sdf_settings& settings, fnt::sdf_glyph& out)
	{
		const std::int32_t spread = settings.spread_px;
		const std::uint32_t limit = settings.max_bitmap_px;
		if (out.glyph >= static_cast<std::uint64_t>(face->num_glyphs)) {
			fail(out, "glyph " + std::to_string(out.glyph) + " is not in the font (" + std::to_string(face->num_glyphs) + " glyphs)");
			return;
		}
		if (std::string problem = composite_problem(face, out.glyph, settings); !problem.empty()) {
			fail(out, std::move(problem));
			return;
		}
		// No hinting: the one SDF size is scaled to every text size, so snapping the outline to the 48 px grid would only
		// distort it (the bytecode interpreter is not even built, snk_ftoption.h). No bitmap: an embedded bitmap strike
		// would go to the bitmap SDF renderer instead of the outline one.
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
		FT_Outline& outline = slot->outline;
		if (static_cast<std::uint32_t>(outline.n_points) > settings.max_outline_points) {
			fail(out, too_many("points", outline.n_points, settings.max_outline_points));
			return;
		}
		if (static_cast<std::uint32_t>(outline.n_contours) > settings.max_contours) {
			fail(out, too_many("contours", outline.n_contours, settings.max_contours));
			return;
		}
		if (outline.n_points == 0 || outline.n_contours == 0) {
			empty_glyph(out);
			return;
		}
		const bitmap_estimate size = estimate_bitmap(outline, spread);
		// The estimate is up to 1 px over in each direction, so the exact size is checked again after rendering.
		if (size.width > limit + 1.0 || size.height > limit + 1.0) {
			fail(out, "glyph " + std::to_string(out.glyph) + " is larger than " + std::to_string(limit) + " px");
			return;
		}
		// Defence in depth: under today's ceilings (2048 px) a bitmap needs at most ~55 MB, so no test reaches this.
		if (size.width * size.height * static_cast<double>(sdf_bytes_per_px) > static_cast<double>(fnt::sdf_memory_budget_bytes)) {
			fail(out, "glyph " + std::to_string(out.glyph) + " is over the SDF memory budget");
			return;
		}
		if (std::string problem = work_problem(outline, spread); !problem.empty()) {
			fail(out, std::move(problem));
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
	// Off is FreeType's default; set anyway, the memory budget (sdf_bytes_per_px) counts no bitmap per contour.
	const FT_Bool overlaps = 0;
	if (const FT_Error error = FT_Property_Set(library.library, "sdf", "overlaps", &overlaps); error != 0) {
		fail_all(result, "FT_Property_Set(sdf, overlaps): " + error_text(error));
		return result;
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

std::vector<std::uint32_t> fnt::glyph_indices(std::span<const std::byte> font_bytes, std::span<const char32_t> codepoints,
	std::uint32_t face_index)
{
	std::vector<std::uint32_t> result(codepoints.size(), 0u);
	if (result.empty() || face_index > sdf_max_face_index || !detail::memory_face_bytes_ok(font_bytes)) {
		return result;
	}
	library_guard library;
	if (FT_Init_FreeType(&library.library) != 0) {
		return result;
	}
	face_guard face;
	if (FT_New_Memory_Face(library.library, reinterpret_cast<const FT_Byte*>(font_bytes.data()), static_cast<FT_Long>(font_bytes.size()),
			static_cast<FT_Long>(face_index), &face.face) != 0) {
		return result;
	}
	for (std::size_t i = 0; i < codepoints.size(); ++i) {
		result[i] = static_cast<std::uint32_t>(FT_Get_Char_Index(face.face, static_cast<FT_ULong>(codepoints[i])));
	}
	return result;
}
