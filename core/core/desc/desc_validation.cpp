#include <snk/desc/desc_validation.h>
#include <format>
#include <utility>

void desc::validation_report::error(std::string_view json_path, std::string message)
{
	add(res::diagnostic_severity::error, json_path, std::move(message));
}

void desc::validation_report::warning(std::string_view json_path, std::string message)
{
	add(res::diagnostic_severity::warning, json_path, std::move(message));
}

void desc::validation_report::add(res::diagnostic_severity severity, std::string_view json_path, std::string message)
{
	if (m_items.size() == max_items) {
		++m_left_out;
		return;
	}
	m_items.push_back({ severity, "check", {}, std::string{ json_path }, std::move(message) });
}

std::vector<res::diagnostic> desc::validation_report::take()
{
	if (m_left_out > 0) {
		m_items.push_back({ res::diagnostic_severity::warning, "check", {}, {}, std::format("and {} more problem(s) of this document", m_left_out) });
		m_left_out = 0;
	}
	return std::exchange(m_items, {});
}
