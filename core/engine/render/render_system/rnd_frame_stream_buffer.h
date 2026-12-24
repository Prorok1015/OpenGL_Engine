#pragma once
#include <snk/common/snk_api.h>

#include <cstddef>
#include <cstdint>
#include <memory>

namespace rnd::driver
{
	class buffer_interface;
	class driver_interface;
	class vertex_array_interface;
}

namespace ds { class memory_rows; }

namespace rnd
{
	class frame_stream;

	// The GPU side of the frame's vertex stream: one vertex and one index buffer kept over the frames.
	class SNK_API frame_stream_buffer
	{
	public:
		frame_stream_buffer();
		~frame_stream_buffer();
		frame_stream_buffer(const frame_stream_buffer&) = delete;
		frame_stream_buffer& operator=(const frame_stream_buffer&) = delete;

		// Once a frame, before its passes; `stream` null or empty leaves the frame without one.
		void upload(driver::driver_interface& drv, const frame_stream* stream);

		// Null while the frame has no stream.
		driver::vertex_array_interface* vertex_array() const;
		// Whether the range of a draw is inside what this frame uploaded.
		bool fits(std::uint32_t count, std::uint32_t base_vertex, std::uint32_t base_index) const;

		// Of the last upload: what the next frame's stream reserves.
		std::size_t vertex_count() const { return m_vertex_count; }
		std::size_t index_count() const { return m_index_count; }
		void report_memory(ds::memory_rows& rows) const;

	private:
		void ensure_resources(driver::driver_interface& drv);

		std::unique_ptr<driver::vertex_array_interface> m_vertex_array;
		std::shared_ptr<driver::buffer_interface> m_vertex_buffer;
		std::shared_ptr<driver::buffer_interface> m_index_buffer;
		std::size_t m_vertex_capacity = 0;
		std::size_t m_index_capacity = 0;
		std::size_t m_vertex_count = 0;
		std::size_t m_index_count = 0;
	};
}
