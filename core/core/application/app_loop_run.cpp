#include <snk/application/app_loop_run.h>
#include <snk/common/logger/engine_log.h>
#include <exception>

app::loop_run::loop_run(ds::app_data_storage& storage)
	: m_storage(storage), m_loop(storage.require<app_loop_service_interface>())
{
}

bool app::loop_run::step()
{
	if (m_state == state::over) {
		return false;
	}
	try {
		// Inside the guard: a loop that failed halfway through init() still gets its term().
		if (m_state == state::new_run) {
			m_state = state::running;
			m_loop.init(m_storage);
		}
		if (!m_loop.should_stop()) {
			m_loop.on_step(m_storage);
			return true;
		}
	} catch (...) {
		terminate_after_error();
		throw;
	}
	m_state = state::over;
	m_loop.term(m_storage);
	return false;
}

// The error of the frame is the one that propagates, not one of term().
void app::loop_run::terminate_after_error()
{
	m_state = state::over;
	try {
		m_loop.term(m_storage);
	} catch (const std::exception& e) {
		egLOG_ERROR("app", "loop term failed after a step error: {}", e.what());
	} catch (...) {
		egLOG_ERROR("app", "loop term failed after a step error");
	}
}
