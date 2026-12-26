#include "edt_localization_problems.h"

#include <snk/resource/res_system.h>
#include <snk/scene/scn_localization_checks.h>
#include <snk/scene/scn_text_key.h>

#include <entt/entt.hpp>

#include <algorithm>
#include <memory>

namespace
{
	// The keys of a row's notes: enough to find them, not a list of an untranslated language.
	constexpr std::size_t k_max_noted_keys = 200;

	std::vector<edt::problem> to_rows(const std::vector<loc::finding>& found)
	{
		std::vector<edt::problem> rows;
		for (const loc::finding& each : found) {
			edt::problem row;
			row.severity = edt::problem_severity::warning;
			row.file = each.file;
			row.code = edt::localization_problem_publisher::source;
			row.message = loc::describe(each);
			row.notes.assign(each.keys.begin(), each.keys.begin() + std::min(each.keys.size(), k_max_noted_keys));
			rows.push_back(std::move(row));
		}
		return rows;
	}
}

void edt::localization_problem_publisher::publish(problem_list& problems, std::uint64_t key, res::resource_system& resources,
	const res::tag& manifest_tag, const std::vector<localization_world>& worlds)
{
	m_key = key;
	std::shared_ptr<loc::localization_desc> manifest;
	if (resources.exists(manifest_tag)) manifest = resources.require_sync<loc::localization_desc>(manifest_tag).get_sync();
	if (!manifest) {
		// A manifest that does not load is a row of the resource's own.
		if (std::exchange(m_shown, false)) problems.clear(source);
		return;
	}

	std::vector<std::shared_ptr<loc::string_table_desc>> loaded;
	std::vector<loc::checked_table> tables;
	for (const loc::localization_language& language : manifest->languages) {
		for (const res::tag& tag : language.tables) {
			std::shared_ptr<loc::string_table_desc> table;
			if (resources.exists(tag)) table = resources.require_sync<loc::string_table_desc>(tag).get_sync();
			tables.push_back({ language.code, tag.string(), table ? &table->strings : nullptr });
			loaded.push_back(std::move(table));
		}
	}

	std::vector<loc::named_key> keys;
	for (const localization_world& world : worlds) {
		for (const auto [entity, named] : world.state->view<const scn::text_key>().each()) {
			if (!named.key.empty()) keys.push_back({ world.file, named.key });
		}
	}

	std::vector<loc::finding> found = loc::check_tables(manifest->base, tables);
	std::vector<loc::finding> unknown = loc::check_keys(keys, tables);
	found.insert(found.end(), std::make_move_iterator(unknown.begin()), std::make_move_iterator(unknown.end()));

	m_shown = !found.empty();
	if (m_shown) {
		problems.set(source, to_rows(found));
	} else {
		problems.clear(source);
	}
}

void edt::localization_problem_publisher::clear(problem_list& problems)
{
	m_key.reset();
	if (std::exchange(m_shown, false)) problems.clear(source);
}
