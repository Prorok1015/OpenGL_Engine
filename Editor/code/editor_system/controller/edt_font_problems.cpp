#include "edt_font_problems.h"
#include <snk/resource/res_system.h>
#include <algorithm>
#include <format>
#include <map>
#include <utility>

namespace
{
	edt::problem row(edt::problem_severity severity, const res::tag& tag, std::string message, std::string code = {})
	{
		edt::problem item;
		item.severity = severity;
		item.file = std::string(tag.view());
		item.message = std::move(message);
		item.code = std::move(code);
		return item;
	}

	std::string diagnostic_text(const res::diagnostic& item)
	{
		return item.json_path.empty() ? item.reason : std::format("{}: {}", item.json_path, item.reason);
	}
}

std::vector<edt::problem> edt::font_problem_publisher::to_problems(const res::tag& tag, const font_load& load, const rnd::font_lookup& lookup)
{
	std::vector<problem> out;
	if (load.pending) {
		return out;
	}
	bool failed_with_a_reason = false;
	for (const res::diagnostic& item : load.diagnostics) {
		const bool error = item.severity == res::diagnostic_severity::error;
		failed_with_a_reason = failed_with_a_reason || error;
		// A diagnostic of another file (a parent, the .ttf) says whose it is.
		const bool own = item.resource.empty() || item.resource == tag.view();
		out.push_back(row(error ? problem_severity::error : problem_severity::warning, tag,
			own ? diagnostic_text(item) : std::format("{}: {}", item.resource, diagnostic_text(item)), item.kind));
	}
	if (!load.font) {
		if (!failed_with_a_reason) {
			out.push_back(row(problem_severity::error, tag, "the font could not be loaded"));
		}
		return out;
	}
	if (load.font->metrics().kerning_left_out) {
		out.push_back(row(problem_severity::warning, tag, "a kerning table of the font is damaged or asks for more work than a real font does: its kerning is left out"));
	}
	const rnd::font_chain chain = rnd::walk_font_chain(tag, lookup);
	for (const std::string& line : chain.problems) {
		out.push_back(row(problem_severity::warning, tag, line));
	}
	return out;
}

void edt::font_problem_publisher::follow(problem_list& problems, std::uint64_t revision, const lister& list, const loader& load)
{
	if (revision == m_revision && !m_pending) {
		return;
	}
	m_revision = revision;
	m_pending = false;

	std::vector<res::tag> tags = list();
	std::ranges::sort(tags, [](const res::tag& a, const res::tag& b) { return a.view() < b.view(); });
	const std::size_t not_loaded = tags.size() > k_max_fonts ? tags.size() - k_max_fonts : 0;
	tags.resize(std::min(tags.size(), k_max_fonts));

	// Every font once per pass: the files of the project, and the fallbacks they name.
	std::map<std::string, font_load> loads;
	const auto load_of = [&](const res::tag& tag) -> const font_load& {
		auto it = loads.find(std::string(tag.view()));
		if (it == loads.end()) {
			it = loads.emplace(std::string(tag.view()), load(tag)).first;
			if (it->second.pending) m_pending = true;
		}
		return it->second;
	};

	std::vector<problem> rows;
	for (const res::tag& tag : tags) {
		const font_load& own = load_of(tag);
		bool chain_pending = false;
		const rnd::font_lookup lookup = [&](const res::tag& other) -> std::shared_ptr<const rnd::font_resource> {
			const font_load& found = load_of(other);
			chain_pending = chain_pending || found.pending;
			return found.font;
		};
		std::vector<problem> found = to_problems(tag, own, lookup);
		if (chain_pending) {
			// A fallback still loading would read as a missing one: this font is judged in the next pass.
			continue;
		}
		rows.insert(rows.end(), std::make_move_iterator(found.begin()), std::make_move_iterator(found.end()));
	}
	if (not_loaded > 0) {
		problem item;
		item.severity = problem_severity::warning;
		item.message = std::format("{} more font file(s) were not looked at (at most {} are)", not_loaded, k_max_fonts);
		rows.push_back(std::move(item));
	}
	if (rows.size() > k_max_rows) {
		const std::size_t rest = rows.size() - k_max_rows;
		rows.resize(k_max_rows);
		problem item;
		item.severity = problem_severity::warning;
		item.message = std::format("and {} more problem(s) of fonts", rest);
		rows.push_back(std::move(item));
	}

	m_keep.clear();
	for (auto& [name, loaded] : loads) {
		if (loaded.keep) m_keep.push_back(std::move(loaded.keep));
	}
	if (rows.empty()) {
		if (m_published) problems.clear(source);
		m_published = false;
		m_rows.clear();
		return;
	}
	if (m_published && rows.size() == m_rows.size() && std::ranges::equal(rows, m_rows, [](const problem& a, const problem& b) {
		return a.severity == b.severity && a.file == b.file && a.message == b.message && a.code == b.code;
	})) {
		return;
	}
	m_rows = rows;
	problems.set(source, std::move(rows));
	m_published = true;
}

void edt::font_problem_publisher::clear(problem_list& problems)
{
	if (m_published) problems.clear(source);
	m_published = false;
	m_pending = false;
	m_revision = ~std::uint64_t{ 0 };
	m_rows.clear();
	m_keep.clear();
}

edt::font_load edt::load_font(res::resource_system& resources, const res::tag& tag)
{
	auto handle = resources.require<rnd::font_resource>(tag);
	font_load out;
	if (handle.has_error()) {
		res::diagnostics_collector collector;
		collector.collect(handle.get_control_block());
		out.diagnostics = collector.items();
		if (out.diagnostics.empty()) {
			res::diagnostic item;
			item.reason = handle.error_text();
			out.diagnostics.push_back(std::move(item));
		}
	} else if (!handle.is_ready()) {
		out.pending = true;
	} else {
		out.font = handle.get();
	}
	out.keep = std::make_shared<decltype(handle)>(std::move(handle));
	return out;
}
