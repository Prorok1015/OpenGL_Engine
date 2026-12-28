#include "edt_render_pipeline_problems.h"
#include <snk/render/rnd_render_system.h>
#include <format>
#include <utility>

std::vector<edt::problem> edt::pipeline_problem_publisher::to_problems(const std::vector<rnd::pipeline_problem>& items)
{
	std::vector<problem> out;
	out.reserve(items.size());
	for (const rnd::pipeline_problem& item : items) {
		problem row;
		row.severity = item.code == rnd::k_mode_without_program_code || item.code == rnd::k_unknown_setting_code || item.code == rnd::k_linear_not_encoded_code
			|| item.code == rnd::k_setting_value_code
			? problem_severity::warning : problem_severity::error;
		row.file = std::string(item.scope.view());
		row.code = item.code;
		row.message = item.json_pointer.empty() ? item.message : std::format("{}: {}", item.json_pointer, item.message);
		out.push_back(std::move(row));
	}
	return out;
}

void edt::pipeline_problem_publisher::follow(problem_list& problems, std::uint64_t generation,
	const std::function<std::vector<rnd::pipeline_problem>()>& snapshot, const std::function<bool(const res::tag&)>& edited)
{
	bool changed = false;
	if (generation != m_generation) {
		m_generation = generation;
		m_rows = to_problems(snapshot());
		changed = true;
	}
	std::vector<bool> hidden;
	if (!m_rows.empty()) {
		hidden.reserve(m_rows.size());
		for (const problem& row : m_rows) {
			hidden.push_back(edited(res::tag{ row.file }));
		}
	}
	if (!changed && hidden == m_hidden) {
		return;
	}
	m_hidden = std::move(hidden);
	std::vector<problem> shown;
	for (std::size_t i = 0; i < m_rows.size(); ++i) {
		if (!m_hidden[i]) {
			shown.push_back(m_rows[i]);
		}
	}
	if (shown.empty()) {
		problems.clear(source);
	} else {
		problems.set(source, std::move(shown));
	}
}
