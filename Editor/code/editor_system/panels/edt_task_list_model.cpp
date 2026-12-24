#include "edt_task_list_model.h"

#include <boost/json/array.hpp>
#include <boost/json/object.hpp>

#include <algorithm>
#include <unordered_map>
#include <utility>

namespace json = boost::json;

namespace
{
	std::string text_of(const json::object& from, std::string_view key)
	{
		const json::value* found = from.if_contains(key);
		return found && found->is_string() ? std::string(found->as_string()) : std::string{};
	}

	bool flag_of(const json::object& from, std::string_view key)
	{
		const json::value* found = from.if_contains(key);
		return found && found->is_bool() && found->as_bool();
	}
}

edt::task_list_model::task_list_model(ports from)
	: m_ports(std::move(from))
{
}

void edt::task_list_model::refresh(double now)
{
	const bool reopened = m_asked && (now < *m_asked || now - *m_asked > k_closed_after_seconds);
	if (reopened) {
		m_rows.clear();
		m_cancelled.clear();
		m_refusal.clear();
	} else if (!m_stale && m_asked && now - *m_asked < k_refresh_seconds) {
		return;
	}
	m_asked = now;
	m_stale = false;

	std::optional<std::vector<row>> listed = jobs();
	if (!listed) {
		m_rows.clear();
		return;
	}
	std::unordered_map<std::uint64_t, std::size_t> by_id;
	for (std::size_t i = 0; i < listed->size(); ++i) by_id.emplace((*listed)[i].id, i);

	for (const row& before : m_rows) {
		if (!before.editor_job || before.status == state::cancelled || by_id.contains(before.id)) continue;
		if (!was_cancelled(before.id)) continue;
		ended gone{ before, now + k_cancelled_shown_seconds };
		gone.last.status = state::cancelled;
		gone.last.cancellable = false;
		m_cancelled.push_back(std::move(gone));
	}
	std::erase_if(m_cancelled, [now](const ended& gone) { return now >= gone.until; });

	std::vector<ds::task_info> tasks = m_ports.tasks();
	std::ranges::sort(tasks, {}, &ds::task_info::id);
	std::vector<row> engine;
	for (const ds::task_info& task : tasks) {
		const bool waits = task.status == ds::task_status::pending;
		if (const auto job = by_id.find(task.id); job != by_id.end()) {
			row& own = (*listed)[job->second];
			if (waits && own.status == state::running) own.status = state::waiting;
			continue;
		}
		engine.push_back({ task.id, task.name, task.progress_text, task.progress, waits ? state::waiting : state::running });
	}

	for (const ended& gone : m_cancelled) listed->push_back(gone.last);
	std::ranges::sort(*listed, {}, &row::id);
	listed->insert(listed->end(), engine.begin(), engine.end());
	m_rows = std::move(*listed);
}

std::optional<std::vector<edt::task_list_model::row>> edt::task_list_model::jobs()
{
	const cmd::result result = m_ports.invoke("job.list", json::object{});
	const json::object* answer = result.ok ? result.value.if_object() : nullptr;
	const json::value* list = answer ? answer->if_contains("jobs") : nullptr;
	if (!list || !list->is_array()) {
		m_error = result.error.empty() ? "job.list gave no answer" : result.error;
		return std::nullopt;
	}
	m_error.clear();
	std::vector<row> out;
	out.reserve(list->as_array().size());
	for (const json::value& item : list->as_array()) {
		const json::object& job = item.as_object();
		row next;
		next.id = job.at("id").to_number<std::uint64_t>();
		next.name = text_of(job, "label");
		next.note = text_of(job, "note");
		next.fraction = job.at("fraction").to_number<float>();
		next.status = flag_of(job, "cancel_requested") ? state::cancelling : state::running;
		next.editor_job = true;
		next.cancellable = flag_of(job, "cancellable");
		out.push_back(std::move(next));
	}
	return out;
}

bool edt::task_list_model::was_cancelled(std::uint64_t job)
{
	const cmd::result result = m_ports.invoke("job.get", json::object{ { "id", job } });
	const json::object* answer = result.ok ? result.value.if_object() : nullptr;
	return answer && text_of(*answer, "status") == "cancelled";
}

void edt::task_list_model::cancel(std::uint64_t job)
{
	const cmd::result result = m_ports.invoke("job.cancel", json::object{ { "id", job } });
	m_refusal = result.ok ? std::string{} : result.error;
	m_stale = true;
}
