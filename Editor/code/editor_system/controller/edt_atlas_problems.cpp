#include "edt_atlas_problems.h"
#include <format>
#include <set>
#include <string>
#include <utility>

std::vector<edt::problem> edt::atlas_problem_publisher::to_problems(std::span<const rnd::atlas_problem> items, const font_namer& name_of)
{
	std::vector<problem> rows;
	std::set<std::pair<std::string, std::string>> told;
	std::size_t left_out = 0;
	for (const rnd::atlas_problem& item : items) {
		const res::tag tag = name_of ? name_of(item.font) : res::tag{};
		std::string file(tag.view());
		if (!told.emplace(file, item.message).second) continue;
		if (rows.size() >= k_max_rows) {
			++left_out;
			continue;
		}
		problem row;
		row.severity = problem_severity::warning;
		row.file = std::move(file);
		row.message = item.message;
		rows.push_back(std::move(row));
	}
	if (left_out > 0) {
		problem more;
		more.severity = problem_severity::note;
		more.message = std::format("{} more atlas problem{} not listed", left_out, left_out == 1 ? " is" : "s are");
		rows.push_back(std::move(more));
	}
	return rows;
}

void edt::atlas_problem_publisher::follow(problem_list& problems, std::uint64_t generation, std::span<const rnd::atlas_problem> items,
	const font_namer& name_of)
{
	if (generation == m_generation) return;
	m_generation = generation;
	std::vector<problem> rows = to_problems(items, name_of);
	if (rows.empty()) {
		drop(problems);
		return;
	}
	problems.set(source, std::move(rows));
	m_published = true;
}

void edt::atlas_problem_publisher::drop(problem_list& problems)
{
	if (m_published) problems.clear(source);
	m_published = false;
}

void edt::atlas_problem_publisher::clear(problem_list& problems)
{
	drop(problems);
	m_generation = ~std::uint64_t{ 0 };
}
