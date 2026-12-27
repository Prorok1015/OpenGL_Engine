#include <snk/scene/scn_localization_checks.h>

#include <snk/common/text_escape.h>
#include <snk/scene/scn_text_key.h>

#include <algorithm>
#include <array>
#include <format>
#include <map>
#include <set>
#include <tuple>

namespace
{
	// Prefabs that instantiate one another have no end.
	constexpr int k_max_depth = 32;
	constexpr std::size_t k_shown_key_bytes = 120;

	using key_set = std::set<std::string, std::less<>>;
	using language_entries = std::map<std::string, std::map<std::string, const loc::string_entry*, std::less<>>, std::less<>>;

	class findings
	{
	public:
		void add(loc::finding_kind kind, std::string_view language, std::string_view file, std::string_view key)
		{
			of(kind, language, file).insert(std::string{ key });
		}

		key_set& of(loc::finding_kind kind, std::string_view language, std::string_view file)
		{
			return m_found[{ std::string{ file }, kind, std::string{ language } }];
		}

		std::vector<loc::finding> take() const
		{
			std::vector<loc::finding> out;
			out.reserve(m_found.size());
			for (const auto& [where, keys] : m_found) {
				const auto& [file, kind, language] = where;
				out.push_back({ kind, language, file, { keys.begin(), keys.end() } });
			}
			return out;
		}

	private:
		std::map<std::tuple<std::string, loc::finding_kind, std::string>, key_set> m_found;
	};

	// The forms the rule of the language takes for some count, asked of the rule itself.
	std::array<bool, loc::k_plural_forms> forms_used_by(std::string_view language)
	{
		std::array<bool, loc::k_plural_forms> used{};
		used[static_cast<std::size_t>(loc::plural_form::other)] = true;
		for (std::int64_t count = 0; count < 200; ++count) {
			used[static_cast<std::size_t>(loc::plural_form_of(language, count))] = true;
		}
		return used;
	}

	std::vector<std::string> names_of(const loc::string_entry& entry)
	{
		key_set names;
		for (const auto& form : entry.forms) {
			if (!form) continue;
			for (std::string& name : loc::placeholders_of(*form)) names.insert(std::move(name));
		}
		return { names.begin(), names.end() };
	}

	bool has_every_form(const loc::string_entry& entry, const std::array<bool, loc::k_plural_forms>& used)
	{
		for (std::size_t i = 0; i < loc::k_plural_forms; ++i) {
			if (used[i] && !entry.forms[i]) return false;
		}
		return true;
	}

	std::string_view what_of(loc::finding_kind kind)
	{
		switch (kind) {
		case loc::finding_kind::missing_key: return "key(s) of the base language are not translated, the base string is shown";
		case loc::finding_kind::extra_key: return "key(s) are not in the base language";
		case loc::finding_kind::placeholders: return "string(s) have other {names} than the base one";
		case loc::finding_kind::missing_form: return "plural string(s) lack a form the language uses";
		case loc::finding_kind::duplicate_key: return "key(s) are in an earlier table of the language already";
		case loc::finding_kind::unreadable_entry: return "key(s) hold neither a string nor plural forms";
		case loc::finding_kind::unreadable_table: return "the string table did not load";
		case loc::finding_kind::unknown_key: return "key(s) a text_key names are in no string table";
		}
		return "";
	}

	struct key_walk
	{
		const scn::ecs_assembler& assembler;
		std::vector<std::string>& keys;
		std::vector<res::tag>& instantiated;
		// The files being expanded: prefabs that instantiate one another would otherwise branch at every level.
		std::vector<res::tag> open;

		void visit(const scn::prefab_desc::prefab_node& written, const res::tag& of_file, int depth)
		{
			if (depth > k_max_depth) return;
			scn::prefab_desc::prefab_node expanded;
			res::tag source;
			const bool instance = scn::expand_instance(assembler, written, expanded, source, of_file);
			const scn::prefab_desc::prefab_node& spawned = instance ? expanded : written;
			if (!source.string().empty()) instantiated.push_back(source);
			for (const auto& [name, component] : spawned.components) {
				if (component.type_name != scn::text_key_desc::__type) continue;
				component.parent_desc.wait();
				const boost::json::object composed = scn::compose_component_json(component, component.parent_desc.get().get());
				const boost::json::value* key = composed.if_contains("key");
				if (key && key->is_string() && !key->get_string().empty()) keys.emplace_back(key->get_string().c_str());
			}
			const bool enters = !source.string().empty();
			if (enters) {
				if (std::ranges::any_of(open, [&source](const res::tag& tag) { return tag.string() == source.string(); })) return;
				open.push_back(source);
			}
			const res::tag inside = enters ? source : of_file;
			for (const auto& child : spawned.children) visit(child, inside, depth + 1);
			if (enters) open.pop_back();
		}
	};
}

std::vector<loc::finding> loc::check_tables(std::string_view base, std::span<const checked_table> tables)
{
	findings found;
	language_entries languages;
	std::map<std::string, std::string, std::less<>> first_table;
	for (const checked_table& table : tables) {
		first_table.emplace(table.language, table.file);
		if (!table.strings) {
			(void)found.of(finding_kind::unreadable_table, table.language, table.file);
			continue;
		}
		auto& entries = languages[table.language];
		for (const auto& [key, entry] : table.strings->entries) {
			if (!entries.emplace(key, &entry).second) found.add(finding_kind::duplicate_key, table.language, table.file, key);
			if (entry.plural && !has_every_form(entry, forms_used_by(table.language))) {
				found.add(finding_kind::missing_form, table.language, table.file, key);
			}
		}
		for (const auto& [key, value] : table.strings->unreadable) {
			found.add(finding_kind::unreadable_entry, table.language, table.file, key);
		}
	}

	const auto base_entries = languages.find(base);
	if (base_entries == languages.end()) return found.take();
	for (const auto& [language, entries] : languages) {
		if (language == base) continue;
		const auto primary = languages.find(primary_language(language));
		for (const auto& [key, entry] : base_entries->second) {
			const bool translated = entries.contains(key) || (primary != languages.end() && primary->second.contains(key));
			if (!translated) found.add(finding_kind::missing_key, language, first_table.find(language)->second, key);
		}
		for (const checked_table& table : tables) {
			if (table.language != language || !table.strings) continue;
			for (const auto& [key, entry] : table.strings->entries) {
				const auto original = base_entries->second.find(key);
				if (original == base_entries->second.end()) {
					found.add(finding_kind::extra_key, language, table.file, key);
					continue;
				}
				if (names_of(entry) != names_of(*original->second)) {
					found.add(finding_kind::placeholders, language, table.file, key);
				}
				if (original->second->plural && !entry.plural && !has_every_form(entry, forms_used_by(language))) {
					found.add(finding_kind::missing_form, language, table.file, key);
				}
			}
		}
	}
	return found.take();
}

std::vector<loc::finding> loc::check_keys(std::span<const named_key> keys, std::span<const checked_table> tables)
{
	findings found;
	for (const named_key& named : keys) {
		const bool known = std::ranges::any_of(tables, [&named](const checked_table& table) {
			return table.strings && table.strings->entries.contains(named.key);
		});
		if (!known) found.add(finding_kind::unknown_key, {}, named.file, named.key);
	}
	return found.take();
}

void loc::collect_text_keys(const scn::ecs_assembler& assembler, const scn::prefab_desc::prefab_node& node, const res::tag& file,
	std::vector<std::string>& keys, std::vector<res::tag>& instantiated)
{
	key_walk walk{ assembler, keys, instantiated, { file } };
	walk.visit(node, file, 0);
}

std::string loc::describe(const finding& found, std::size_t max_keys)
{
	std::string out;
	if (!found.language.empty()) out = std::format("'{}': ", text_escape::escaped_text(found.language, k_shown_key_bytes));
	if (found.kind == finding_kind::unreadable_table) return out + std::string{ what_of(found.kind) };
	out += std::format("{} {}", found.keys.size(), what_of(found.kind));
	for (std::size_t i = 0; i < found.keys.size() && i < max_keys; ++i) {
		out += i == 0 ? ": " : ", ";
		out += text_escape::escaped_text(found.keys[i], k_shown_key_bytes);
	}
	if (found.keys.size() > max_keys) out += ", ...";
	return out;
}
