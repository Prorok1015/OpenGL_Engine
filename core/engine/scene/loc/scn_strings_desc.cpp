#include <snk/scene/scn_strings_desc.h>

#include <snk/common/logger/engine_log.h>
#include <snk/common/text_escape.h>

#include <algorithm>

namespace
{
	constexpr std::array<std::string_view, loc::k_plural_forms> k_form_names{ "one", "few", "many", "other" };
	constexpr std::size_t k_logged_key_bytes = 120;

	std::optional<loc::string_entry> entry_of(const json::value& value)
	{
		loc::string_entry entry;
		if (const json::string* text = value.if_string()) {
			entry.forms[static_cast<std::size_t>(loc::plural_form::other)] = std::string(*text);
			return entry;
		}
		const json::object* forms = value.if_object();
		if (!forms || !forms->contains("other")) return std::nullopt;
		entry.plural = true;
		for (const auto& member : *forms) {
			const auto name = std::ranges::find(k_form_names, std::string_view(member.key()));
			if (name == k_form_names.end() || !member.value().is_string()) return std::nullopt;
			entry.forms[static_cast<std::size_t>(name - k_form_names.begin())] = std::string(member.value().as_string());
		}
		return entry;
	}

	json::value json_of(const loc::string_entry& entry)
	{
		const auto& other = entry.forms[static_cast<std::size_t>(loc::plural_form::other)];
		if (!entry.plural) return json::value(json::string(other.value_or(std::string{})));
		json::object forms;
		for (std::size_t i = 0; i < loc::k_plural_forms; ++i) {
			if (entry.forms[i]) forms[k_form_names[i]] = *entry.forms[i];
		}
		return forms;
	}
}

json::value desc::json_codec<loc::string_table_entries>::to_json(const loc::string_table_entries& strings)
{
	std::map<std::string_view, json::value> sorted;
	for (const auto& [key, value] : strings.unreadable) sorted.emplace(key, value);
	for (const auto& [key, entry] : strings.entries) sorted.insert_or_assign(key, json_of(entry));
	json::object out;
	for (auto& [key, value] : sorted) out[key] = std::move(value);
	return out;
}

bool desc::json_codec<loc::string_table_entries>::from_json(loc::string_table_entries& strings, const json::value& in)
{
	strings = {};
	const json::object* object = in.if_object();
	if (!object) {
		egLOG_WARN("loc", "string_table_desc: /strings: expected an object, the table has no strings");
		return false;
	}
	for (const auto& member : *object) {
		const std::string key(member.key());
		if (std::optional<loc::string_entry> entry = entry_of(member.value())) {
			strings.entries.emplace(key, std::move(*entry));
		} else {
			egLOG_WARN("loc", "string_table_desc: /strings/{}: a string or plural forms with \"other\" expected",
				text_escape::escaped_text(key, k_logged_key_bytes));
			// Not of the storage of the file's json, which does not outlive the load.
			strings.unreadable.emplace(key, json::value(member.value(), json::storage_ptr{}));
		}
	}
	return true;
}
