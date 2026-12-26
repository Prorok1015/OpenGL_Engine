#include "edt_localization_problems.h"

#include <snk/model_codec/res_tag.h>
#include <snk/resource/res_system.h>

#include <algorithm>

namespace
{
	// The keys of a row's notes: enough to find them, not a list of an untranslated language.
	constexpr std::size_t k_max_noted_keys = 200;

	edt::problem to_row(const loc::finding& found)
	{
		edt::problem row;
		row.severity = edt::problem_severity::warning;
		row.file = found.file;
		row.code = edt::localization_problem_publisher::source;
		row.message = loc::describe(found);
		row.notes.assign(found.keys.begin(), found.keys.begin() + std::min(found.keys.size(), k_max_noted_keys));
		return row;
	}
}

edt::loaded_string_tables edt::load_string_tables(res::resource_system& resources, const res::tag& manifest_tag)
{
	loaded_string_tables out;
	if (!resources.exists(manifest_tag)) return out;
	// A manifest that does not load is a row of the resource's own.
	out.manifest = resources.require_sync<loc::localization_desc>(manifest_tag).get_sync();
	if (!out.manifest) return out;
	for (const loc::localization_language& language : out.manifest->languages) {
		for (const res::tag& tag : language.tables) {
			std::shared_ptr<const loc::string_table_desc> table;
			if (resources.exists(tag)) table = resources.require_sync<loc::string_table_desc>(tag).get_sync();
			out.tables.push_back({ language.code, tag.string(), table ? &table->strings : nullptr });
			out.held.push_back(std::move(table));
		}
	}
	return out;
}

void edt::localization_problem_publisher::publish(problem_list& problems, std::uint64_t tables_revision, std::uint64_t keys_version,
	const table_loader& load, const std::vector<loc::named_key>& keys)
{
	if (m_tables_revision != tables_revision) {
		m_loaded = load();
		m_table_findings = m_loaded.manifest ? loc::check_tables(m_loaded.manifest->base, m_loaded.tables)
			: std::vector<loc::finding>{};
	}
	m_tables_revision = tables_revision;
	m_keys_version = keys_version;

	std::vector<problem> rows;
	if (m_loaded.manifest) {
		for (const loc::finding& found : m_table_findings) rows.push_back(to_row(found));
		for (const loc::finding& found : loc::check_keys(keys, m_loaded.tables)) rows.push_back(to_row(found));
	}
	if (!rows.empty()) {
		m_shown = true;
		problems.set(source, std::move(rows));
	} else if (std::exchange(m_shown, false)) {
		problems.clear(source);
	}
}

void edt::localization_problem_publisher::clear(problem_list& problems)
{
	m_tables_revision.reset();
	m_loaded = {};
	m_table_findings.clear();
	if (std::exchange(m_shown, false)) problems.clear(source);
}
