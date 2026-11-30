#include "edt_anim_problems.h"
#include <algorithm>
#include <format>
#include <string>
#include <utility>

std::vector<edt::problem> edt::anim_problem_publisher::to_problems(const std::vector<scn::timeline_player_problem>& items)
{
	std::vector<problem> out;
	out.reserve(items.size());
	for (const scn::timeline_player_problem& item : items) {
		problem row;
		row.severity = item.warning ? problem_severity::warning : problem_severity::error;
		row.file = std::string(item.clip.view());
		row.message = item.pointer.empty() ? item.reason : std::format("{}: {}", item.pointer, item.reason);
		const bool known = std::ranges::any_of(out, [&row](const problem& other) {
			return other.file == row.file && other.message == row.message;
		});
		if (!known) {
			out.push_back(std::move(row));
		}
	}
	return out;
}

void edt::anim_problem_publisher::follow(problem_list& problems, std::uint64_t generation,
	const std::function<std::vector<scn::timeline_player_problem>()>& snapshot)
{
	if (generation == m_generation) {
		return;
	}
	m_generation = generation;
	std::vector<problem> now = to_problems(snapshot());
	if (now.empty()) {
		if (m_published) {
			problems.clear(source);
		}
		m_published = false;
		return;
	}
	problems.set(source, std::move(now));
	m_published = true;
}
