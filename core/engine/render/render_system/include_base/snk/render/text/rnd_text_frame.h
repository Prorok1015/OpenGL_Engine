#pragma once

#include <snk/render/text/rnd_text_services.h>

#include <cstdint>
#include <memory>
#include <memory_resource>
#include <span>
#include <vector>

#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec4.hpp>

namespace rnd
{
	// A glyph of a text_run whose atlas cell is ready, in the units of the text's size from the top-left corner of its
	// box, y down (glyph_quad).
	struct text_glyph
	{
		glm::vec2 position{ 0.0f };
		glm::vec2 extent{ 0.0f };
		// {u0, v0, u1, v1} in its atlas page.
		glm::vec4 uv_rect{ 0.0f };
		std::uint32_t page = 0;
		std::uint32_t line = 0;
	};

	enum class text_render_mode : std::uint8_t
	{
		blend,
		cutout,
	};

	// The text of one entity in a frame (EPIC-68 section 4.5). The layout is the cached one; snapping to the view's
	// pixels and the smallest drawn size are the drawing's, which knows the view.
	struct text_run
	{
		glm::mat4 world{ 1.0f };
		glm::vec4 color{ 1.0f };
		text_render_mode render_mode = text_render_mode::blend;
		bool pixel_snap = true;
		std::shared_ptr<const text_layout> layout;
		// Its glyphs that draw this frame (text_frame::glyphs_of). A glyph whose cell is not ready yet is left out; the
		// others keep the places the layout gave them.
		std::uint32_t first_glyph = 0;
		std::uint32_t glyph_count = 0;
	};

	// The texts of one world, for every camera of the world.
	struct text_world
	{
		// scn::world_context::get_id(): one world per id within a frame, and a packet's order does not change it.
		std::uint32_t world = 0;
		// text_frame::runs_of.
		std::uint32_t first_run = 0;
		std::uint32_t run_count = 0;
	};

	// What the extract stage found to write, in frame_context::data. Its lists live on the frame allocator;
	// frame_context is reset at frame_end, before the next frame resets the allocator, so the runs let go of their
	// layouts in time.
	struct text_frame
	{
		explicit text_frame(std::pmr::memory_resource* memory)
			: worlds(memory)
			, runs(memory)
			, glyphs(memory)
		{
		}

		std::span<const text_run> runs_of(const text_world& world) const
		{
			return std::span<const text_run>(runs).subspan(world.first_run, world.run_count);
		}

		std::span<const text_glyph> glyphs_of(const text_run& run) const
		{
			return std::span<const text_glyph>(glyphs).subspan(run.first_glyph, run.glyph_count);
		}

		std::pmr::vector<text_world> worlds;
		std::pmr::vector<text_run> runs;
		std::pmr::vector<text_glyph> glyphs;
	};
}
