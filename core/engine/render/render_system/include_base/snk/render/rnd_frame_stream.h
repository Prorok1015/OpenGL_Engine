#pragma once
#include <snk/render/rnd_render_packet.hpp>
#include <snk/common/engine_assert.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory_resource>
#include <span>
#include <vector>

namespace rnd
{
	// Counter-clockwise from the bottom left corner.
	using stream_quad = std::array<stream_vertex, 4>;

	// What a frame_stream_geometry draw takes: ind_begin and indices_count of draw_call_t, with vx_begin 0.
	struct stream_range
	{
		std::uint32_t ind_begin = 0;
		std::uint32_t indices_count = 0;
	};

	// The vertices made anew each frame (text, UI quads), EPIC-85 section 3.3. Extraction fills it, the renderer uploads it
	// once before the passes. In frame_context::data, on the frame allocator, as the packets.
	//
	// The material of a draw from it must take the stream's vertex: location 0 position, 1 uv, 2 colour. The engine's scene
	// shaders do not (their location 1 is the normal). Whoever adds the draw checks that, once per material: the passes do not.
	class frame_stream
	{
	public:
		explicit frame_stream(std::pmr::memory_resource* memory) : m_vertices(memory), m_indices(memory) {}

		void reserve(std::size_t vertices, std::size_t indices)
		{
			m_vertices.reserve(vertices);
			m_indices.reserve(indices);
		}

		// The indices count from the start of the stream, so ranges appended one after another are one range together.
		stream_range append_quads(std::span<const stream_quad> quads)
		{
			ASSERT_MSG(m_indices.size() + quads.size() * 6 <= std::numeric_limits<std::uint32_t>::max(),
				"the frame's vertex stream is over 32-bit indices");
			const stream_range range{ static_cast<std::uint32_t>(m_indices.size()), static_cast<std::uint32_t>(quads.size() * 6) };
			for (const stream_quad& quad : quads) {
				const auto first = static_cast<std::uint32_t>(m_vertices.size());
				m_vertices.insert(m_vertices.end(), quad.begin(), quad.end());
				m_indices.insert(m_indices.end(), { first, first + 1, first + 2, first + 2, first + 3, first });
			}
			return range;
		}

		std::span<const stream_vertex> vertices() const { return m_vertices; }
		std::span<const std::uint32_t> indices() const { return m_indices; }

	private:
		std::pmr::vector<stream_vertex> m_vertices;
		std::pmr::vector<std::uint32_t> m_indices;
	};
}
