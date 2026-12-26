#include "edt_strings_autosave.h"

#include <boost/json.hpp>

#include <algorithm>
#include <map>
#include <utility>

namespace json = boost::json;

namespace
{
	constexpr std::int64_t k_format = 1;

	json::value json_of(const std::optional<loc::string_entry>& entry)
	{
		if (!entry) return nullptr;
		loc::string_table_entries one;
		one.entries.emplace("entry", *entry);
		return desc::json_codec<loc::string_table_entries>::to_json(one).as_object().at("entry");
	}

	// False: the value is neither null nor what a table may hold for a key.
	bool read_entry(const json::value& value, std::optional<loc::string_entry>& out)
	{
		if (value.is_null()) return true;
		loc::string_table_entries one;
		desc::json_codec<loc::string_table_entries>::from_json(one, json::object{ { "entry", value } });
		const auto found = one.entries.find("entry");
		if (found == one.entries.end()) {
			// A plural without "other" is what a half translated key is in the window.
			const json::object* forms = value.if_object();
			if (!forms) return false;
			json::object filled = *forms;
			if (filled.contains("other")) return false;
			filled["other"] = "";
			loc::string_table_entries again;
			desc::json_codec<loc::string_table_entries>::from_json(again, json::object{ { "entry", std::move(filled) } });
			const auto partial = again.entries.find("entry");
			if (partial == again.entries.end()) return false;
			out = partial->second;
			out->forms[static_cast<std::size_t>(loc::plural_form::other)].reset();
			return std::ranges::any_of(out->forms, [](const auto& form) { return form.has_value(); });
		}
		out = found->second;
		return std::ranges::any_of(out->forms, [](const auto& form) { return form.has_value(); });
	}
}

std::vector<std::byte> edt::write_strings_autosave(const std::vector<edited_string>& edits)
{
	// A key that is in twice (an edit of it, and a text of it that did not go back) takes another group of its file.
	std::map<std::string, std::vector<json::object>> by_file;
	for (const edited_string& edit : edits) {
		std::vector<json::object>& groups = by_file[edit.file.string()];
		auto free = std::ranges::find_if(groups, [&](const json::object& keys) { return !keys.contains(edit.key); });
		if (free == groups.end()) free = groups.emplace(groups.end());
		(*free)[edit.key] = json::object{ { "was", json_of(edit.was) }, { "now", json_of(edit.now) } };
	}
	json::array tables;
	for (auto& [file, groups] : by_file) {
		for (json::object& keys : groups) tables.push_back(json::object{ { "file", file }, { "keys", std::move(keys) } });
	}
	const std::string text = json::serialize(json::object{ { "format", k_format }, { "tables", std::move(tables) } });
	const std::byte* data = reinterpret_cast<const std::byte*>(text.data());
	return { data, data + text.size() };
}

edt::read_strings_autosave_result edt::read_strings_autosave(std::span<const std::byte> bytes)
{
	read_strings_autosave_result out;
	const auto refuse = [&out](const char* why) {
		out.edits.clear();
		out.error = why;
		return out;
	};
	if (bytes.size() > k_max_strings_autosave) return refuse("the record is too large");
	boost::system::error_code ec;
	json::parse_options options;
	options.max_depth = 16;
	const json::value root = json::parse(std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()), ec, {}, options);
	const json::object* object = ec ? nullptr : root.if_object();
	const json::value* format = object ? object->if_contains("format") : nullptr;
	const json::value* tables = object ? object->if_contains("tables") : nullptr;
	if (!format || !format->is_int64() || format->as_int64() != k_format || !tables || !tables->is_array()) {
		return refuse("it is not a record of the string tables");
	}
	for (const json::value& table : tables->as_array()) {
		const json::object* named = table.if_object();
		const json::value* file = named ? named->if_contains("file") : nullptr;
		const json::value* keys = named ? named->if_contains("keys") : nullptr;
		if (!file || !file->is_string() || !keys || !keys->is_object()) return refuse("a table of the record names no file or keys");
		for (const auto& member : keys->as_object()) {
			edited_string edit;
			edit.file = res::tag{ std::string(file->as_string()) };
			edit.key = member.key();
			const json::object* sides = member.value().if_object();
			const json::value* was = sides ? sides->if_contains("was") : nullptr;
			const json::value* now = sides ? sides->if_contains("now") : nullptr;
			if (!was || !now || !read_entry(*was, edit.was) || !read_entry(*now, edit.now)) {
				return refuse("a key of the record is no string");
			}
			out.edits.push_back(std::move(edit));
		}
	}
	return out;
}
