#include "edt_metrics_model.h"

#include <utility>

edt::metrics_model::metrics_model(invoke_fn invoke)
	: m_invoke(std::move(invoke))
{
}

void edt::metrics_model::refresh(double now)
{
	if (m_asked && now >= *m_asked && now - *m_asked < k_refresh_seconds) {
		return;
	}
	m_asked = now;
	cmd::result result = m_invoke("metrics.get", boost::json::object{});
	if (!result.ok || !result.value.is_object()) {
		m_error = result.error.empty() ? "metrics.get gave no answer" : result.error;
		m_answer.clear();
		return;
	}
	m_error.clear();
	m_answer = std::move(result.value.as_object());
}
