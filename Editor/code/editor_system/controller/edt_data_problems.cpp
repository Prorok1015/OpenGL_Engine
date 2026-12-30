#include "edt_data_problems.h"
#include "edt_desc_problems.h"
#include <snk/common/text_escape.h>
#include <snk/desc/desc_system.h>
#include <snk/resource/resolvers/res_control_block.hpp>
#include <algorithm>
#include <format>
#include <unordered_set>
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

	struct references
	{
		bool settled = true;
		std::vector<res::tag> files;
	};

	// Everything the document's fields loaded, at any depth: a check reads them, and a change of one is a change of its verdict.
	references references_of(const std::shared_ptr<core::res::res_control_block_base>& document)
	{
		references out;
		std::unordered_set<const void*> seen{ document.get() };
		std::vector<std::shared_ptr<core::res::res_control_block_base>> pending{ document };
		while (!pending.empty()) {
			const auto block = std::move(pending.back());
			pending.pop_back();
			for (const res::child_link& link : block->diagnostics.read().children) {
				const auto child = link.block.lock();
				if (!child || !seen.insert(child.get()).second) continue;
				if (child->status.load(std::memory_order_acquire) == core::res::res_status::pending) out.settled = false;
				if (const std::string file = child->diagnostics.read().resource; !file.empty() && !file.starts_with("memory://")) {
					out.files.emplace_back(file);
				}
				pending.push_back(child);
			}
		}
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
	std::erase_if(m_loading, [&](const loading& now) {
		if (listed(now.document.view())) return false;
		if (!now.check.done()) m_abandoned.push_back(now.check);
		return true;
	});
	m_waiting.clear();
	for (const res::tag& document : documents) {
		if (std::ranges::find(m_loading, document, &loading::document) != m_loading.end()) continue;
		const auto known = m_verdicts.find(document.view());
		if (known == m_verdicts.end() || known->second.stamp != stamp_of(known->second.files, stamp)) m_waiting.push_back(document);
	}
	std::ranges::reverse(m_waiting);
}

bool edt::data_problem_publisher::check_running() const
{
	return std::ranges::any_of(m_loading, [](const loading& now) { return !now.check.done(); })
		|| std::ranges::any_of(m_abandoned, [](const auto& check) { return !check.done(); });
}

bool edt::data_problem_publisher::judge(loading& now, const stamper& stamp, const checks& check)
{
	if (!now.handle.is_ready() && !now.handle.has_error()) return false;
	const references refers = references_of(now.handle.get_control_block());
	if (!refers.settled) return false;
	const std::shared_ptr<desc::desc_base> document = now.handle.is_ready() ? now.handle.get() : nullptr;
	if (document && check.descs && check.tasks && !now.check.valid() && check.descs->has_validator(document->get_type())) {
		if (check_running()) return false;
		now.check = check.tasks->run(ds::lane::compute, ds::task_desc{ "Check a data document", "desc", false },
			[descs = check.descs, document](ds::task_context&) { return descs->validate(*document); });
	}
	if (!now.check.done()) return false;

	verdict out;
	out.files.push_back(now.document);
	if (document) {
		if (const res::tag parent = document->get_parent(); parent.is_valid()) out.files.push_back(parent);
	}
	out.files.insert(out.files.end(), refers.files.begin(), refers.files.end());
	res::diagnostics_collector collector;
	now.handle.collect_into(collector);
	for (const res::diagnostic& item : collector.items()) {
		// What another file says of itself is that file's row.
		if (item.resource.empty() || item.resource == now.document.view()) out.rows.push_back(row_of(now.document, item));
	}
	if (now.handle.has_error() && out.rows.empty()) {
		out.rows.push_back(row_of(now.document, { res::diagnostic_severity::error, std::string{ res::diagnostic_kind::load }, {}, {}, now.handle.error_text() }));
	}
	if (now.check.valid() && now.check.status() == ds::task_status::ready) {
		for (const res::diagnostic& item : now.check.get()) out.rows.push_back(row_of(now.document, item));
	}
	out.stamp = stamp_of(out.files, stamp);
	m_verdicts.insert_or_assign(std::string(now.document.view()), std::move(out));
	return true;
}

void edt::data_problem_publisher::follow(problem_list& problems, std::uint64_t revision, std::uint64_t code, const lister& list,
	const stamper& stamp, const loader& load, const checks& check)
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
		m_loading.push_back({ .document = document, .handle = load(document, m_verdicts.contains(document.view())) });
	}
	std::size_t judged = 0;
	for (auto it = m_loading.begin(); it != m_loading.end();) {
		if (judge(*it, stamp, check)) {
			it = m_loading.erase(it);
			++judged;
		} else {
			++it;
		}
	}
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
	// A check runs the module's code over its data: nothing of them may go while it does.
	for (const loading& now : m_loading) {
		now.check.cancel();
		now.check.wait();
	}
	for (const auto& check : m_abandoned) {
		check.cancel();
		check.wait();
	}
	m_abandoned.clear();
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
