#pragma once

#include <snk/common/snk_api.h>
#include <snk/render/rnd_frame_stream.h>
#include <snk/render/text/rnd_glyph_atlas.h>
#include <snk/render/text/rnd_text_frame.h>
#include <snk/render/text/rnd_text_layout.h>

#include <cstdint>
#include <memory_resource>
#include <optional>
#include <span>
#include <vector>

#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec4.hpp>

// The quads of a text in the frame's vertex stream (EPIC-68 section 4.5). Entity space: the origin at the top-left corner
// of the text's box, x right, y up, so a glyph's y (down, in the layout) is negated.
namespace rnd
{
	// The quad of a glyph is its whole atlas cell, the letter with the distance field around it, so the letter itself
	// takes the box the font's metrics give it.
	inline text_glyph glyph_over_cell(const glyph_quad& quad, const glyph_cell& cell, float size,
		const glyph_atlas_options& atlas)
	{
		const float units_per_px = size / static_cast<float>(atlas.em_px);
		const glm::vec2 top_left = quad.origin + glm::vec2(cell.offset.x, -cell.offset.y) * units_per_px;
		return { top_left, glm::vec2(cell.size) * units_per_px, cell.uv_rect(atlas.page_size), cell.page, quad.line,
			quad.baseline, quad.position.x };
	}

	struct text_geometry_style
	{
		glm::vec4 color{ 1.0f };
		text_render_mode render_mode = text_render_mode::blend;
		// overflow: clip. Quads and their uv are cut to the box on every axis it is positive on; 0: no limit there.
		glm::vec2 clip_box{ 0.0f };
		// Each quad is made larger by this, x right and y down, so that the shadow of its glyph fits in it.
		glm::vec2 shadow_offset{ 0.0f };
	};

	// pixel = entity.xy * scale + offset, for a view that keeps the text's plane square to the pixels.
	struct pixel_grid
	{
		glm::vec2 scale{ 1.0f };
		glm::vec2 offset{ 0.0f };
	};

	// nullopt for a perspective view and for one that turns or shears the text against the screen: nothing snaps there.
	SNK_API std::optional<pixel_grid> pixel_grid_of(const glm::mat4& clip_from_entity, glm::ivec2 viewport_size);

	struct text_page_range
	{
		std::uint32_t page = 0;
		stream_range range;
	};

	// One range per atlas page the glyphs use, in the order the pages first appear; none when nothing is left to draw.
	// With `grid` each glyph is moved by what brings its letter's left edge and its line's baseline onto a pixel. It is moved after
	// the clipping, so the part of a glyph that is cut does not depend on where the camera stands. Allocates nothing but what `stream` and
	// `ranges` grow by (at most 4 vertices and 6 indices a glyph).
	SNK_API void append_text_quads(frame_stream& stream, std::span<const text_glyph> glyphs,
		const text_geometry_style& style, const std::optional<pixel_grid>& grid, std::pmr::vector<text_page_range>& ranges);
}
