#include "edt_data_problems.h"
#include "edt_desc_problems.h"
#include <snk/common/text_escape.h>
#include <snk/resource/res_diagnostics.h>
#include <algorithm>
#include <format>
#include <utility>

namespace
{
	constexpr std::size_t k_max_message_bytes = 1000;

	edt::problem row_of(const res::tag& document, const res::diagnostic& item)
	{
		edt::problem out = edt::desc_problem_publisher::to_problem(item);
		out.file = std::string(document.view());
		out.message = text_escape::escaped_message(out.message, k_max_message_bytes);
		return out;
	}

	bool same_row(const edt::problem& a, const edt::problem& b)
	{
		return a.severity == b.severity && a.file == b.file && a.code == b.code && a.message == b.message && a.notes == b.notes;
	}
}

std::string edt::data_problem_publisher::stamp_of(const std::vector<res::tag>& files, const stamper& stamp)
{
	std::string text;
	for (const res::tag& file : files) text += stamp(file) + '|';
	return text;
}

void edt::data_problem_publisher::relist(const lister& list, const stamper& stamp)
{
	std::vector<res::tag> documents = list();
	std::ranges::sort(documents, {}, &res::tag::view);
	const auto listed = [&documents](std::string_view name) { return std::ranges::binary_search(documents, name, {}, &res::tag::view); };
	std::erase_if(m_verdicts, [&](const auto& known) { return !listed(known.first); });
	std::erase_if(m_loading, [&](const loading& now) { return !listed(now.document.view()); });
	m_waiting.clear();
	for (const res::tag& document : documents) {
		if (std::ranges::find(m_loading, document, &loading::document) != m_loading.end()) continue;
		const auto known = m_verdicts.find(document.view());
		if (known == m_verdicts.end() || known->second.stamp != stamp_of(known->second.files, stamp)) m_waiting.push_back(document);
	}
	std::ranges::reverse(m_waiting);
}

bool edt::data_problem_publisher::judge(const loading& now, const stamper& stamp)
{
	if (!now.handle.is_ready() && !now.handle.has_error()) return false;
	verdict out;
	out.files.push_back(now.document);
	if (now.handle.is_ready()) {
		if (const res::tag parent = now.handle.get()->get_parent(); parent.is_valid()) out.files.push_back(parent);
	}
	res::diagnostics_collector collector;
	now.handle.collect_into(collector);
	for (const res::diagnostic& item : collector.items()) {
		// What another file says of itself is that file's row.
		if (item.resource.empty() || item.resource == now.document.view()) out.rows.push_back(row_of(now.document, item));
	}
	if (now.handle.has_error() && out.rows.empty()) {
		out.rows.push_back(row_of(now.document, { res::diagnostic_severity::error, std::string{ res::diagnostic_kind::load }, {}, {}, now.handle.error_text() }));
	}
	out.stamp = stamp_of(out.files, stamp);
	m_verdicts.insert_or_assign(std::string(now.document.view()), std::move(out));
	return true;
}

void edt::data_problem_publisher::follow(problem_list& problems, std::uint64_t revision, std::uint64_t code, const lister& list,
	const stamper& stamp, const loader& load)
{
	const bool new_code = std::exchange(m_code, code) != code;
	if (new_code) {
		drop_loads();
		m_verdicts.clear();
	}
	const bool moved = std::exchange(m_revision, revision) != revision || new_code;
	if (moved) relist(list, stamp);
	if (!moved && !reading()) return;
	while (!m_waiting.empty() && m_loading.size() < k_max_at_once) {
		const res::tag document = m_waiting.back();
		m_waiting.pop_back();
		m_loading.push_back({ .document = document, .handle = load(document) });
	}
	const std::size_t judged = std::erase_if(m_loading, [&](const loading& now) { return judge(now, stamp); });
	if (moved || judged > 0) publish(problems);
}

void edt::data_problem_publisher::publish(problem_list& problems)
{
	std::vector<problem> rows;
	std::size_t left_out = 0;
	for (const auto& [name, known] : m_verdicts) {
		for (const problem& item : known.rows) {
			if (rows.size() < k_max_rows) rows.push_back(item);
			else ++left_out;
		}
	}
	if (left_out > 0) {
		problem rest;
		rest.severity = problem_severity::warning;
		rest.message = std::format("and {} more problem(s) of data documents", left_out);
		rows.push_back(std::move(rest));
	}
	if (std::ranges::equal(rows, m_rows, same_row)) return;
	m_rows = rows;
	if (rows.empty()) problems.clear(source);
	else problems.set(source, std::move(rows));
}

void edt::data_problem_publisher::drop_loads()
{
	m_waiting.clear();
	m_loading.clear();
	m_revision = ~std::uint64_t{ 0 };
}

void edt::data_problem_publisher::clear(problem_list& problems)
{
	if (!m_rows.empty()) problems.clear(source);
	m_rows.clear();
	m_verdicts.clear();
	drop_loads();
}
