#include <snk/common/eng_frame_metrics.h>

#include <algorithm>
#include <utility>

namespace
{
	float to_ms(ds::frame_metrics::duration time)
	{
		return std::chrono::duration<float, std::milli>(time).count();
	}
}

ds::frame_metrics::frame_metrics(std::function<time_point()> clock)
	: m_clock(std::move(clock))
{
}

ds::frame_metrics::time_point ds::frame_metrics::now() const
{
	return m_clock ? m_clock() : std::chrono::steady_clock::now();
}

void ds::frame_metrics::watch()
{
	m_watch_until = now() + k_watch_time;
}

void ds::frame_metrics::begin_frame()
{
	if (!m_watch_until) {
		return;
	}
	const time_point at = now();
	if (at >= *m_watch_until) {
		m_watch_until.reset();
		m_watched = false;
		m_published = false;
		m_memory.forget();
		return;
	}
	if (!m_watched) {
		m_watched = true;
		for (table& rows : m_tables) {
			rows = {};
		}
		clear_window(at);
		m_frame_start = at;
		m_memory.refresh(*this);
		return;
	}
	++m_frames;
	m_worst_frame = std::max(m_worst_frame, at - m_frame_start);
	m_frame_start = at;
	for (table& rows : m_tables) {
		end_frame_of(rows);
	}
	if (at - m_window_start >= k_window) {
		publish(at);
	}
	m_memory.refresh(*this);
}

void ds::frame_metrics::add(metric_kind kind, std::string_view name, duration time)
{
	if (!m_watched) {
		return;
	}
	table& to = table_of(kind);
	const std::size_t count = to.rows.size();
	std::size_t index = count;
	for (std::size_t step = 0; step < count; ++step) {
		const std::size_t candidate = (to.next + step) % count;
		if (to.rows[candidate].name == name) {
			index = candidate;
			break;
		}
	}
	if (index == count) {
		to.rows.push_back({ .name = std::string(name) });
	}
	row& found = to.rows[index];
	found.frame += time;
	++found.calls;
	to.next = index + 1;
}

void ds::frame_metrics::add_wait(duration time)
{
	m_wait += time;
}

void ds::frame_metrics::add_draws(std::uint64_t draws, std::uint64_t triangles)
{
	m_draws += draws;
	m_triangles += triangles;
}

void ds::frame_metrics::add_debug_lines(std::uint64_t shown, std::uint64_t dropped)
{
	m_debug_lines += shown;
	m_debug_lines_dropped += dropped;
}

void ds::frame_metrics::end_gpu_frame()
{
	++m_gpu_frames;
}

void ds::frame_metrics::end_frame_of(table& rows)
{
	for (row& item : rows.rows) {
		item.total += item.frame;
		item.worst = std::max(item.worst, item.frame);
		item.frame = {};
	}
	rows.next = 0;
}

std::vector<ds::metric_row> ds::frame_metrics::take(table& rows, std::uint32_t frames)
{
	std::erase_if(rows.rows, [](const row& item) { return item.calls == 0; });
	std::vector<metric_row> out;
	out.reserve(rows.rows.size());
	const float per_frame = 1.f / static_cast<float>(std::max(frames, 1u));
	for (row& item : rows.rows) {
		out.push_back({ .name = item.name, .ms = to_ms(item.total) * per_frame, .worst_ms = to_ms(item.worst),
			.calls = static_cast<float>(item.calls) * per_frame });
		item.total = {};
		item.worst = {};
		item.calls = 0;
	}
	return out;
}

void ds::frame_metrics::clear_window(time_point at)
{
	m_window_start = at;
	m_frames = 0;
	m_gpu_frames = 0;
	m_worst_frame = {};
	m_wait = {};
	m_draws = 0;
	m_triangles = 0;
	m_debug_lines = 0;
	m_debug_lines_dropped = 0;
}

void ds::frame_metrics::publish(time_point at)
{
	const float per_frame = 1.f / static_cast<float>(m_frames);
	m_window.frames = m_frames;
	m_window.frame_ms = to_ms(at - m_window_start) * per_frame;
	m_window.worst_frame_ms = to_ms(m_worst_frame);
	m_window.wait_ms = to_ms(m_wait) * per_frame;
	m_window.draws = static_cast<float>(m_draws) * per_frame;
	m_window.triangles = static_cast<float>(m_triangles) * per_frame;
	m_window.debug_lines = static_cast<float>(m_debug_lines) * per_frame;
	m_window.debug_lines_dropped = static_cast<float>(m_debug_lines_dropped) * per_frame;
	m_window.stages = take(table_of(metric_kind::stage), m_frames);
	m_window.systems = take(table_of(metric_kind::system), m_frames);
	m_window.gpu_passes = take(table_of(metric_kind::gpu_pass), m_gpu_frames);
	m_window.gpu = m_gpu_unsupported ? gpu_metrics::unsupported : m_gpu_frames > 0 ? gpu_metrics::ready : gpu_metrics::measuring;
	m_published = true;
	clear_window(at);
}
