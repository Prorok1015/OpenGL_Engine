#include "edt_font_problems.h"
#include "edt_font_charset.h"
#include <snk/desc/desc_base.hpp>
#include <snk/resource/res_system.h>
#include <algorithm>
#include <format>
#include <map>
#include <set>
#include <tuple>
#include <unordered_set>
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

std::vector<edt::problem> edt::font_problem_publisher::to_problems(const res::tag& tag, const font_load& load, const rnd::font_lookup& lookup, bool with_chain)
{
	std::vector<problem> out;
	if (load.pending) {
		return out;
	}
	bool failed_with_a_reason = false;
	std::set<std::tuple<bool, std::string, std::string>> told;
	for (const res::diagnostic& item : load.diagnostics) {
		const bool error = item.severity == res::diagnostic_severity::error;
		failed_with_a_reason = failed_with_a_reason || error;
		// The desc and the file it names may both report the same missing file: one row.
		if (!told.emplace(error, item.json_path, item.reason).second) continue;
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
	if (with_chain) {
		const rnd::font_chain chain = rnd::walk_font_chain(tag, lookup);
		std::set<std::string> lines;
		for (const std::string& line : chain.problems) {
			if (lines.insert(line).second) out.push_back(row(problem_severity::warning, tag, line));
		}
		// A cut chain may miss a glyph a font past the cut has: the row would blame the charset for it.
		if (chain.problems.empty()) {
			const font_charset_report report = font_charset_report_of(tag, lookup);
			if (report.missing_count > 0) {
				out.push_back(row(problem_severity::warning, tag, std::format("/charset: {} of {} codepoints have no glyph in the font or its fallbacks: {}",
					report.missing_count, report.requested, codepoint_ranges_text(report.missing)), "charset_without_glyphs"));
			}
		}
	}
	return out;
}

namespace
{
	std::string stamp_text(const std::vector<res::tag>& deps, const edt::font_problem_publisher::stamper& stamp)
	{
		std::string text;
		for (const res::tag& dep : deps) {
			const std::string one = stamp(dep);
			text += one.empty() ? "-" : one;
			text += '|';
		}
		return text;
	}

	void add_once(std::vector<res::tag>& tags, const res::tag& tag)
	{
		if (std::ranges::find(tags, tag) == tags.end()) tags.push_back(tag);
	}
}

void edt::font_problem_publisher::follow(problem_list& problems, std::uint64_t revision, const lister& list, const loader& load, const stamper& stamp)
{
	const bool moved = revision != m_revision;
	if (!moved && !m_pending) {
		return;
	}
	m_revision = revision;
	if (moved) {
		std::vector<res::tag> tags = list();
		std::ranges::sort(tags, [](const res::tag& a, const res::tag& b) { return a.view() < b.view(); });
		m_not_loaded = tags.size() > k_max_fonts ? tags.size() - k_max_fonts : 0;
		tags.resize(std::min(tags.size(), k_max_fonts));
		m_listed = std::move(tags);
		std::erase_if(m_entries, [this](const auto& item) {
			return std::ranges::none_of(m_listed, [&item](const res::tag& tag) { return tag.view() == item.first; });
		});
	}

	// Every font once per pass, the fallbacks they name included: at most k_max_fonts loads.
	std::map<std::string, font_load> loads;
	const auto load_of = [&](const res::tag& tag) -> const font_load* {
		auto it = loads.find(std::string(tag.view()));
		if (it != loads.end()) return &it->second;
		if (loads.size() >= k_max_fonts) return nullptr;
		return &loads.emplace(std::string(tag.view()), load(tag)).first->second;
	};

	std::size_t skipped = 0;
	for (const res::tag& tag : m_listed) {
		entry& item = m_entries[std::string(tag.view())];
		const bool judge = moved ? (item.stamp.empty() || item.pending || stamp_text(item.deps, stamp) != item.stamp) : item.pending;
		if (!judge) continue;

		const font_load* own = load_of(tag);
		if (!own) {
			++skipped;
			item.stamp.clear();
			continue;
		}
		bool chain_pending = false;
		bool chain_skipped = false;
		bool chain_incomplete = false;
		std::vector<res::tag> touched;
		std::vector<res::tag> dependencies;
		std::vector<std::shared_ptr<void>> loading;
		const rnd::font_lookup lookup = [&](const res::tag& other) -> std::shared_ptr<const rnd::font_resource> {
			touched.push_back(other);
			const font_load* found = other == tag ? own : load_of(other);
			if (!found) {
				chain_skipped = true;
				return nullptr;
			}
			// Every handle the pass touched is held while a font is loading: a head dropped meanwhile is loaded again next pass.
			loading.push_back(found->keep);
			if (found->pending) chain_pending = true;
			if (!found->font) chain_incomplete = true;
			for (const res::tag& dep : found->depends_on) dependencies.push_back(dep);
			return found->font;
		};
		std::vector<problem> found = to_problems(tag, *own, lookup);
		if (own->pending || chain_pending) {
			// Still loading: the earlier rows stay (no flicker on a reload), and a fallback not there yet is not taken for a missing one.
			item.pending = true;
			item.keep = std::move(loading);
			if (own->pending) item.keep.push_back(own->keep);
			continue;
		}
		if (chain_skipped) {
			found = to_problems(tag, *own, {}, false);
			found.push_back(row(problem_severity::warning, tag, std::format("the fallback chain was not looked at to its end (at most {} fonts are loaded in a pass)", k_max_fonts)));
		}
		item.pending = false;
		item.rows = std::move(found);
		item.deps.clear();
		item.deps.push_back(tag);
		for (const res::tag& dep : own->depends_on) add_once(item.deps, dep);
		for (const res::tag& dep : dependencies) add_once(item.deps, dep);
		for (const res::tag& dep : touched) add_once(item.deps, dep);
		item.keep.clear();
		if (!own->font || chain_skipped || chain_incomplete) {
			// No verdict to keep: judged again at every revision, so the handles of the font and of the chain stay (a font dropped now is loaded again).
			item.stamp.clear();
			item.keep = std::move(loading);
			if (!own->font) item.keep.push_back(own->keep);
		} else {
			item.stamp = stamp_text(item.deps, stamp);
		}
	}

	m_pending = std::ranges::any_of(m_listed, [this](const res::tag& tag) { return m_entries[std::string(tag.view())].pending; });

	std::vector<problem> rows;
	std::set<std::tuple<problem_severity, std::string, std::string, std::string>> seen;
	for (const res::tag& tag : m_listed) {
		for (const problem& item : m_entries[std::string(tag.view())].rows) {
			if (seen.emplace(item.severity, item.file, item.code, item.message).second) rows.push_back(item);
		}
	}
	const std::size_t not_looked_at = m_not_loaded + skipped;
	if (not_looked_at > 0) {
		problem item;
		item.severity = problem_severity::warning;
		item.message = std::format("{} more font file(s) were not looked at (at most {} are)", not_looked_at, k_max_fonts);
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

void edt::font_problem_publisher::drop_handles()
{
	for (auto& [name, item] : m_entries) item.keep.clear();
	m_entries.clear();
	m_listed.clear();
	m_pending = false;
	m_revision = ~std::uint64_t{ 0 };
}

void edt::font_problem_publisher::clear(problem_list& problems)
{
	if (m_published) problems.clear(source);
	m_published = false;
	m_rows.clear();
	m_not_loaded = 0;
	drop_handles();
}

edt::font_ancestry edt::font_ancestors(const res::tag& self, const res::tag& first, const font_parent_lookup& parent_of)
{
	font_ancestry out;
	std::unordered_set<res::tag> met{ self };
	res::tag next = first;
	while (next.is_valid() && !next.view().empty() && out.tags.size() < k_max_font_ancestors) {
		if (!met.insert(next).second) break;
		out.tags.push_back(next);
		const font_parent_step step = parent_of(next);
		if (step.pending) {
			out.pending = true;
			break;
		}
		if (!step.parent) break;
		next = *step.parent;
	}
	return out;
}

edt::font_load edt::load_font(res::resource_system& resources, const res::tag& tag)
{
	// What one request holds: the font's, and the descs of its `__parent` chain while they load (the publisher keeps this while the load goes on).
	struct held_requests
	{
		std::shared_ptr<void> font;
		std::vector<std::shared_ptr<void>> ancestors;
	};
	const auto held = std::make_shared<held_requests>();
	auto handle = resources.require<rnd::font_resource>(tag);
	font_load out;
	if (handle.has_error() || handle.is_ready()) {
		res::diagnostics_collector collector;
		handle.collect_into(collector);
		out.diagnostics = collector.items();
	}
	if (handle.has_error()) {
		if (out.diagnostics.empty()) {
			res::diagnostic item;
			item.reason = handle.error_text();
			out.diagnostics.push_back(std::move(item));
		}
	} else if (!handle.is_ready()) {
		out.pending = true;
	} else {
		out.font = handle.get();
		if (out.font && out.font->file()) out.depends_on.push_back(out.font->file()->get_tag());
		if (out.font) {
			// The `__parent` chain, nearest first: what a font inherits comes from every desc of it, so an edit of a grandparent changes the verdict
			// as one of the parent does (#1715). Each desc is the block the font's own load was built from, so it is asked for, not read again.
			const font_ancestry ancestry = font_ancestors(tag, out.font->parent(), [&](const res::tag& desc_tag) {
				auto request = resources.require<desc::desc_base>(desc_tag);
				font_parent_step step;
				if (request.is_ready()) {
					if (const auto loaded = request.get(); loaded && loaded->get_parent().is_valid()) step.parent = loaded->get_parent();
				} else if (!request.has_error()) {
					step.pending = true;
				}
				held->ancestors.push_back(std::make_shared<decltype(request)>(std::move(request)));
				return step;
			});
			for (const res::tag& ancestor : ancestry.tags) out.depends_on.push_back(ancestor);
			if (ancestry.pending) out.pending = true;
		}
	}
	held->font = std::make_shared<decltype(handle)>(std::move(handle));
	out.keep = held;
	return out;
}
