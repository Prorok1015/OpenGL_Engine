#include "rnd_frame_stream_buffer.h"
#include <snk/render/rnd_frame_stream.h>
#include <snk/driver/rnd_buffer_interface.h>
#include <snk/driver/rnd_buffer_layout.h>
#include <snk/driver/rnd_driver_interface.h>
#include <snk/driver/rnd_vertex_array_interface.h>
#include <snk/common/eng_memory_report.h>
#include <snk/common/eng_profiler.h>

#include <span>

namespace
{
	template<class T>
	void write(rnd::driver::buffer_interface& buffer, std::size_t& capacity, std::span<const T> data)
	{
		if (data.size_bytes() > capacity) {
			capacity = data.size_bytes() * 2;
		}
		// New storage every frame, also at the same size: the GPU may still read the last frame's.
		buffer.reserve(capacity);
		buffer.set_data_ptr(data.data(), data.size());
	}
}

rnd::frame_stream_buffer::frame_stream_buffer() = default;
rnd::frame_stream_buffer::~frame_stream_buffer() = default;

void rnd::frame_stream_buffer::upload(driver::driver_interface& drv, const frame_stream* stream)
{
	PROFILE_SCOPE("FrameStream.Upload");
	m_vertex_count = stream ? stream->vertices().size() : 0;
	m_index_count = stream ? stream->indices().size() : 0;
	if (m_index_count == 0) {
		return;
	}
	ensure_resources(drv);
	write(*m_vertex_buffer, m_vertex_capacity, stream->vertices());
	write(*m_index_buffer, m_index_capacity, stream->indices());
}

rnd::driver::vertex_array_interface* rnd::frame_stream_buffer::vertex_array() const
{
	return m_index_count != 0 ? m_vertex_array.get() : nullptr;
}

bool rnd::frame_stream_buffer::fits(std::uint32_t count, std::uint32_t base_vertex, std::uint32_t base_index) const
{
	// The stream's indices count from its start: any other base vertex reads past it.
	return base_vertex == 0 && base_index <= m_index_count && count <= m_index_count - base_index;
}

void rnd::frame_stream_buffer::report_memory(ds::memory_rows& rows) const
{
	rows.video("vertices of the frame", m_vertex_capacity + m_index_capacity, m_vertex_array ? 2 : 0);
}

void rnd::frame_stream_buffer::ensure_resources(driver::driver_interface& drv)
{
	if (m_vertex_array) {
		return;
	}
	m_vertex_buffer = drv.create_buffer();
	m_vertex_buffer->set_layout({
		{ driver::SHADER_DATA_TYPE::VEC3_F, "position" },
		{ driver::SHADER_DATA_TYPE::VEC2_F, "uv" },
		{ driver::SHADER_DATA_TYPE::VEC4_U8_NORM, "color" },
	});
	m_index_buffer = drv.create_buffer();
	m_vertex_array = drv.create_vertex_array();
	m_vertex_array->add_vertex_buffer(m_vertex_buffer);
	m_vertex_array->set_index_buffer(m_index_buffer);
}
