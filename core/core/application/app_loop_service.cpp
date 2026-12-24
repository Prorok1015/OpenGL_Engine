#include <snk/application/app_loop_service.h>
#include <snk/common/eng_frame_metrics.h>
#include <snk/common/eng_profiler.h>
#include <snk/common/logger/engine_log.h>
#include <chrono>
#include <optional>
#include <thread>

std::optional<std::chrono::steady_clock::time_point> app::frame_deadline(std::chrono::steady_clock::time_point frame_start, int fps)
{
	if (fps <= 0) {
		return std::nullopt;
	}
	return frame_start + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::nanoseconds(1'000'000'000 / fps));
}

app::loop_service::loop_service(frame_stage_registry& stages, deterministic_time time, frame_control* control)
	: m_stages(stages), m_time(time), m_control(control)
{
}

void app::loop_service::init(ds::app_data_storage& storage)
{
	m_stop_requested = false;
	m_frames = 0;
	m_steps = 0;
	m_settled = false;
	m_ready_frame.reset();
	if (m_control) m_control->restart();
	m_stages.run_init_hooks(storage);
	m_previous_time = std::chrono::steady_clock::now();
}

void app::loop_service::on_step(ds::app_data_storage& storage)
{
	PROFILE_FRAME("MainThread");
	PROFILE_SCOPE("FrameTotal");

	const auto current_time = std::chrono::steady_clock::now();
	std::chrono::duration<float> dt = current_time - m_previous_time;
	m_previous_time = current_time;
	if (m_control) m_control->begin_frame();
	ds::frame_metrics* const metrics = storage.has_value<ds::frame_metrics>() ? &storage.require<ds::frame_metrics>() : nullptr;
	if (metrics) metrics->begin_frame();

	if (m_time.enabled()) {
		if (!m_ready_frame && (!m_ready_probe || m_ready_probe(storage))) {
			m_ready_frame = m_frames;
		}
		const auto limit = static_cast<std::uint64_t>(m_time.freeze_after_frames);
		const bool frozen = limit > 0 && m_ready_frame && m_frames >= *m_ready_frame + limit;
		if (frozen && m_frames == *m_ready_frame + limit) {
			egLOG_INFO("app", "deterministic time frozen after {} frames (ready at frame {})", limit, *m_ready_frame);
		}
		if (frozen && !m_settled && (!m_settled_probe || m_settled_probe(storage))) {
			m_settled = true;
			if (m_control) m_control->mark_settled();
			// run_headless.sh waits for this line before it takes a screenshot.
			egLOG_INFO("app", "deterministic scene settled at frame {}", m_frames);
		}
		dt = std::chrono::duration<float>(frozen ? 0.f : m_time.fixed_dt);
		++m_frames;
	}
	// After the freeze: a held time thaws for the frames app.advance granted.
	if (m_control) dt = std::chrono::duration<float>(m_control->take_dt(dt.count()));

	stage_context ctx{ storage, dt };
	m_stages.run(ctx);

	++m_steps;
	if (m_exit_after_frames > 0 && m_steps == m_exit_after_frames) {
		egLOG_INFO("app", "exit after {} frames (app/exit_after_frames)", m_steps);
		request_stop();
	}
	if (m_stop_requested) {
		return;
	}
	if (const auto deadline = frame_deadline(current_time, m_frame_limit)) {
		const bool measured = metrics && metrics->watched();
		const auto wait_start = measured ? metrics->now() : ds::frame_metrics::time_point{};
		if (m_sleep_until) {
			m_sleep_until(*deadline);
		} else {
			std::this_thread::sleep_until(*deadline);
		}
		if (measured) metrics->add_wait(metrics->now() - wait_start);
	}
}

void app::loop_service::term(ds::app_data_storage& storage)
{
	m_stages.run_term_hooks(storage);
}
