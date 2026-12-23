#include <snk/render/text/rnd_text_geometry.h>

#include <glm/common.hpp>
#include <glm/packing.hpp>

#include <algorithm>
#include <cmath>

namespace
{
	// The stream's colour is premultiplied; a cutout writes depth, so it keeps the colour whole under a full alpha.
	std::uint32_t vertex_color(const rnd::text_geometry_style& style)
	{
		const glm::vec4 color = glm::clamp(style.color, 0.0f, 1.0f);
		if (style.render_mode == rnd::text_render_mode::cutout) {
			return glm::packUnorm4x8(glm::vec4(glm::vec3(color), 1.0f));
		}
		return glm::packUnorm4x8(glm::vec4(glm::vec3(color) * color.a, color.a));
	}

	// Moves the end of [from, to] that `by` points at outwards, and the texture coordinates with it.
	void extend(float& from, float& to, float& uv_from, float& uv_to, float by)
	{
		if (by == 0.0f || to <= from) {
			return;
		}
		const float uv_by = by * (uv_to - uv_from) / (to - from);
		if (by > 0.0f) {
			to += by;
			uv_to += uv_by;
		} else {
			from += by;
			uv_from += uv_by;
		}
	}

	// Cuts [from, to] to [0, limit] and moves the texture coordinates with it; false when nothing is left.
	bool cut(float& from, float& to, float& uv_from, float& uv_to, float limit)
	{
		if (limit <= 0.0f) {
			return to > from;
		}
		const float low = std::max(from, 0.0f);
		const float high = std::min(to, limit);
		if (high <= low) {
			return false;
		}
		const float uv_per_unit = (uv_to - uv_from) / (to - from);
		uv_to = uv_from + (high - from) * uv_per_unit;
		uv_from += (low - from) * uv_per_unit;
		from = low;
		to = high;
		return true;
	}

	// `point` is the glyph's left edge and its line's baseline: every glyph of a line moves up or down by the same amount,
	// so letters of different heights keep a common baseline.
	glm::vec2 snap_shift(const std::optional<rnd::pixel_grid>& grid, glm::vec2 point)
	{
		if (!grid) {
			return glm::vec2(0.0f);
		}
		const glm::vec2 pixel = point * grid->scale + grid->offset;
		return (glm::round(pixel) - pixel) / grid->scale;
	}

	bool append_glyph(rnd::frame_stream& stream, const rnd::text_glyph& glyph, const rnd::text_geometry_style& style,
		std::uint32_t color, const std::optional<rnd::pixel_grid>& grid, rnd::stream_range& range)
	{
		float left = glyph.position.x;
		float right = glyph.position.x + glyph.extent.x;
		float top = glyph.position.y;
		float bottom = glyph.position.y + glyph.extent.y;
		glm::vec4 uv = glyph.uv_rect;
		extend(left, right, uv.x, uv.z, style.shadow_offset.x);
		extend(top, bottom, uv.y, uv.w, style.shadow_offset.y);
		if (!cut(left, right, uv.x, uv.z, style.clip_box.x) || !cut(top, bottom, uv.y, uv.w, style.clip_box.y)) {
			return false;
		}
		const glm::vec2 shift = snap_shift(grid, { glyph.position.x, -glyph.baseline });
		const float x0 = left + shift.x;
		const float x1 = right + shift.x;
		const float y_low = -bottom + shift.y;
		const float y_high = -top + shift.y;
		const rnd::stream_quad quad{ {
			{ { x0, y_low, 0.0f }, { uv.x, uv.w }, color },
			{ { x1, y_low, 0.0f }, { uv.z, uv.w }, color },
			{ { x1, y_high, 0.0f }, { uv.z, uv.y }, color },
			{ { x0, y_high, 0.0f }, { uv.x, uv.y }, color },
		} };
		const rnd::stream_range added = stream.append_quads({ &quad, 1 });
		if (range.indices_count == 0) {
			range = added;
		} else {
			range.indices_count += added.indices_count;
		}
		return true;
	}
}

std::optional<rnd::pixel_grid> rnd::pixel_grid_of(const glm::mat4& clip_from_entity, glm::ivec2 viewport_size)
{
	constexpr float k_tolerance = 1e-5f;
	const glm::mat4& m = clip_from_entity;
	const float x = m[0][0];
	const float y = m[1][1];
	const float w = m[3][3];
	// m[2][3] too: the text lies in z = 0, where a perspective view that faces it has m[0][3] and m[1][3] of zero.
	const bool orthographic = std::abs(m[0][3]) <= k_tolerance && std::abs(m[1][3]) <= k_tolerance
		&& std::abs(m[2][3]) <= k_tolerance && w > 0.0f;
	const bool square = std::abs(m[0][1]) <= k_tolerance * std::abs(y) && std::abs(m[1][0]) <= k_tolerance * std::abs(x);
	if (!orthographic || !square || x == 0.0f || y == 0.0f || viewport_size.x <= 0 || viewport_size.y <= 0) {
		return std::nullopt;
	}
	const glm::vec2 half = glm::vec2(viewport_size) * 0.5f;
	return pixel_grid{ glm::vec2(x, y) / w * half, (glm::vec2(m[3][0], m[3][1]) / w + 1.0f) * half };
}

void rnd::append_text_quads(frame_stream& stream, std::span<const text_glyph> glyphs, const text_geometry_style& style,
	const std::optional<pixel_grid>& grid, std::pmr::vector<text_page_range>& ranges)
{
	const std::uint32_t color = vertex_color(style);
	for (std::size_t first = 0; first < glyphs.size(); ++first) {
		const std::uint32_t page = glyphs[first].page;
		const auto of_page = [page](const text_glyph& glyph) { return glyph.page == page; };
		if (std::any_of(glyphs.begin(), glyphs.begin() + first, of_page)) {
			continue;
		}
		text_page_range added{ page, {} };
		for (const text_glyph& glyph : glyphs.subspan(first)) {
			if (glyph.page == page) {
				append_glyph(stream, glyph, style, color, grid, added.range);
			}
		}
		if (added.range.indices_count != 0) {
			ranges.push_back(added);
		}
	}
}
