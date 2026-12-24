#include "rnd_pass_times.h"
#include <snk/common/eng_frame_metrics.h>
#include <snk/driver/rnd_driver_interface.h>

#include <chrono>

rnd::pass_times::~pass_times()
{
	for (const frame& kept : m_frames) {
		for (const timed_pass& pass : kept.passes) {
			m_drv.destroy_timer_query(pass.begin);
			m_drv.destroy_timer_query(pass.end);
		}
	}
}

void rnd::pass_times::begin_frame(ds::frame_metrics* metrics)
{
	m_current = nullptr;
	if (!metrics || !metrics->watched()) {
		// What was timed before is of another watch.
		for (frame& kept : m_frames) {
			kept.used = 0;
			kept.drawn = false;
		}
		return;
	}
	if (!m_drv.supports_timer_queries()) {
		metrics->set_gpu_unsupported();
		return;
	}
	m_slot = (m_slot + 1) % k_latency;
	frame& next = m_frames[m_slot];
	hand_over(next, *metrics);
	next.used = 0;
	next.drawn = true;
	m_current = &next;
}

void rnd::pass_times::hand_over(frame& done, ds::frame_metrics& metrics)
{
	// A frame the GPU has not finished is left out: waiting for it would stall the one that is drawn.
	if (!done.drawn || (done.used > 0 && !m_drv.is_query_ready(done.passes[done.used - 1].end))) {
		return;
	}
	for (std::size_t i = 0; i < done.used; ++i) {
		const timed_pass& pass = done.passes[i];
		const std::uint64_t begin = m_drv.get_query_result_ns(pass.begin);
		const std::uint64_t end = m_drv.get_query_result_ns(pass.end);
		const std::chrono::nanoseconds time{ end > begin ? static_cast<std::int64_t>(end - begin) : 0 };
		metrics.add(ds::metric_kind::gpu_pass, pass.name, std::chrono::duration_cast<ds::frame_metrics::duration>(time));
	}
	metrics.end_gpu_frame();
}

void rnd::pass_times::begin_pass(std::string_view pipeline, std::string_view pass)
{
	if (m_current->used == m_current->passes.size()) {
		m_current->passes.push_back({ .name = {}, .begin = m_drv.create_timer_query(), .end = m_drv.create_timer_query() });
	}
	timed_pass& timed = m_current->passes[m_current->used];
	timed.name.assign(pipeline).append(" / ").append(pass);
	m_drv.timestamp_query(timed.begin);
}

void rnd::pass_times::end_pass()
{
	m_drv.timestamp_query(m_current->passes[m_current->used].end);
	++m_current->used;
}

rnd::pass_times::scope::scope(pass_times* times, std::string_view pipeline, std::string_view pass)
	: m_times(times && times->m_current ? times : nullptr)
{
	if (m_times) m_times->begin_pass(pipeline, pass);
}

rnd::pass_times::scope::~scope()
{
	if (m_times) m_times->end_pass();
}
