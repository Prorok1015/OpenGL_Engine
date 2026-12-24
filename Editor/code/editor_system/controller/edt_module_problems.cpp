#include "edt_module_problems.h"
#include <format>
#include <utility>

edt::module_problem_publisher::module_problem_publisher(problem_list& problems, std::function<bool(const std::string&)> is_current)
	: m_problems(problems)
	, m_is_current(std::move(is_current))
{
}

void edt::module_problem_publisher::refused(const std::vector<std::string>& modules)
{
	if (modules.empty()) return;
	m_refused.insert(modules.begin(), modules.end());
	publish();
}

void edt::module_problem_publisher::refresh()
{
	if (std::erase_if(m_refused, m_is_current) > 0) publish();
}

void edt::module_problem_publisher::publish()
{
	std::vector<problem> rows;
	for (const std::string& module : m_refused) {
		problem row;
		row.severity = problem_severity::error;
		row.message = std::format("The module '{}' of the project was not loaded (the log says why). Build it for this editor: "
			"Rebuild in the menu of this row.", module);
		rows.push_back(std::move(row));
	}
	m_problems.set(source, std::move(rows));
}
