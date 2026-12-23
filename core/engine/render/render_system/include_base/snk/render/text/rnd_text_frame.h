#pragma once

#include <cstdint>
#include <memory_resource>
#include <span>
#include <vector>

#include <glm/mat4x4.hpp>
#include <glm/vec2.hpp>
#include <glm/vec4.hpp>

namespace rnd
{
	// In the units of the text's size from the top-left corner of its box, y down (glyph_quad).
	struct text_glyph
	{
		glm::vec2 position{ 0.0f };
		glm::vec2 extent{ 0.0f };
		glm::vec4 uv_rect{ 0.0f };
		std::uint32_t page = 0;
		std::uint32_t line = 0;
		float baseline = 0.0f;
		// The letter's left edge, inside the quad by the field around it: what snaps to a pixel.
		float ink_left = 0.0f;
	};

	enum class text_render_mode : std::uint8_t
	{
		blend,
		cutout,
	};

	// Sizes in ems; an effect of size 0 is off (#1660).
	struct text_effects
	{
		float outline_width = 0.0f;
		float glow_radius = 0.0f;
		// y down, as the text goes.
		glm::vec2 shadow_offset{ 0.0f };
		float shadow_softness = 0.0f;
		glm::vec4 outline_color{ 0.0f };
		glm::vec4 glow_color{ 0.0f };
		glm::vec4 shadow_color{ 0.0f };
	};

	// Snapping to the view's pixels and the smallest drawn size are left to the drawing, which knows the view.
	struct text_run
	{
		glm::mat4 world{ 1.0f };
		glm::vec4 color{ 1.0f };
		text_render_mode render_mode = text_render_mode::blend;
		bool pixel_snap = true;
		// glyph_run::bounds and lines.
		glm::vec2 bounds{ 0.0f };
		std::uint32_t lines = 0;
		// A glyph whose atlas cell is not ready yet is left out; the others keep their places.
		std::uint32_t first_glyph = 0;
		std::uint32_t glyph_count = 0;
		// entt::to_integral of the text's entity: where in the hierarchy its draws go.
		std::uint32_t entity = 0;
		// The entity's scn::spatial_layers.
		std::uint32_t layers = 1u;
		// The em in the units of `world`.
		float size = 1.0f;
		// overflow: clip: the box the glyphs are cut to; 0 on an axis without a limit.
		glm::vec2 clip_box{ 0.0f };
		static constexpr std::uint32_t no_effects = ~std::uint32_t{ 0 };
		// Of text_frame::effects.
		std::uint32_t effects = no_effects;
	};

	struct text_world
	{
		// scn::world_context::get_id(). No packet names its world yet: matching a packet to its texts is US-68-G's,
		// and a world or camera id in render_packet_t is a change of the module layout key.
		std::uint32_t world = 0;
		std::uint32_t first_run = 0;
		std::uint32_t run_count = 0;
	};

	// In frame_context::data, on the frame allocator; it holds no owning pointer, so dropping it with frame_context at
	// frame_end leaves nothing for the next frame's allocator reset.
	struct text_frame
	{
		explicit text_frame(std::pmr::memory_resource* memory)
			: worlds(memory)
			, runs(memory)
			, glyphs(memory)
			, effects(memory)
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

		// Null for a text without any.
		const text_effects* effects_of(const text_run& run) const
		{
			return run.effects == text_run::no_effects ? nullptr : &effects[run.effects];
		}

		std::pmr::vector<text_world> worlds;
		std::pmr::vector<text_run> runs;
		std::pmr::vector<text_glyph> glyphs;
		// Already cut to what can be drawn (drawable_effects).
		std::pmr::vector<text_effects> effects;
	};
}
