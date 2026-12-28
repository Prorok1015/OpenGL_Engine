#include "edt_strings_tables.h"
#include "edt_strings_csv.h"
#include "../controller/edt_desc_file_commands.h"

#include <snk/common/text_escape.h>
#include <snk/resource/res_pretty_json.h>

#include <boost/json.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <utility>

namespace json = boost::json;

namespace
{
	constexpr std::size_t k_other = static_cast<std::size_t>(loc::plural_form::other);
	// Enough to meet every form the CLDR rules of whole numbers have.
	constexpr std::int64_t k_counts_tried = 200;
	constexpr std::size_t k_shown_bytes = 120;

	bool has_infinite_number(const json::value& value, int depth = 0)
	{
		if (depth > 64) return false;
		if (const double* number = value.if_double()) return !std::isfinite(*number);
		if (const json::array* items = value.if_array()) {
			return std::ranges::any_of(*items, [&](const json::value& item) { return has_infinite_number(item, depth + 1); });
		}
		if (const json::object* members = value.if_object()) {
			return std::ranges::any_of(*members, [&](const auto& member) { return has_infinite_number(member.value(), depth + 1); });
		}
		return false;
	}
}

std::string edt::strings_exchange::parse_table(const project_tables& project, const table_file& file, table& out)
{
	out.language = file.language;
	out.file = file.file;
	out.text = &file.text;
	std::string why;
	const auto refuse = [&why](std::string reason) {
		if (why.empty()) why = std::move(reason);
	};
	if (std::ranges::count(project.tables, file.file, &table_file::file) > 1) {
		refuse(std::format("{} is named more than once by the manifest: a table is of one language", shown(file.file.string())));
	}
	if (!file.error.empty()) {
		refuse(shown(file.error));
		return why;
	}
	boost::system::error_code ec;
	json::value root = json::parse(file.text, ec);
	if (ec || !root.is_object()) {
		refuse(std::format("{} is not a JSON object", shown(file.file.string())));
		return why;
	}
	if (has_infinite_number(root)) {
		refuse(std::format("{} holds a number too large", shown(file.file.string())));
		return why;
	}
	if (root.as_object().contains("__parent")) {
		refuse(std::format("{} has a __parent: the strings it inherits would be lost or copied", shown(file.file.string())));
	}
	out.root = std::move(root.as_object());
	if (const json::value* strings = out.root.if_contains("strings");
		strings && !desc::json_codec<loc::string_table_entries>::from_json(out.strings, *strings)) {
		refuse(std::format("{}: \"strings\" is not an object", shown(file.file.string())));
	}
	if (const json::value* notes = out.root.if_contains("notes"); notes && notes->is_object()) {
		for (const auto& note : notes->as_object()) {
			if (note.value().is_string()) out.notes.emplace(note.key(), note.value().as_string().c_str());
		}
	}
	return why;
}

std::string edt::strings_exchange::parse_tables(const project_tables& project, std::string_view language, std::vector<table>& out)
{
	for (const table_file& file : project.tables) {
		if (file.language != project.base && file.language != language) continue;
		table read;
		if (std::string why = parse_table(project, file, read); !why.empty()) return why;
		out.push_back(std::move(read));
	}
	return {};
}

std::string edt::strings_exchange::shown(std::string_view text)
{
	return text_escape::escaped_text(text, k_shown_bytes);
}

const loc::string_entry* edt::strings_exchange::entry_of(const std::vector<table>& tables, std::string_view language, const std::string& key)
{
	for (const table& each : tables) {
		if (each.language != language) continue;
		if (const auto found = each.strings.entries.find(key); found != each.strings.entries.end()) return &found->second;
	}
	return nullptr;
}

std::string edt::strings_exchange::text_of(const loc::string_entry* entry, std::size_t form)
{
	return entry && entry->forms[form] ? edt::with_unix_newlines(*entry->forms[form]) : std::string{};
}

std::string edt::strings_exchange::base_text(const loc::string_entry& entry, std::size_t form)
{
	return text_of(&entry, entry.forms[form] ? form : k_other);
}

std::set<std::size_t> edt::strings_exchange::forms_of(std::string_view language)
{
	std::set<std::size_t> out{ k_other };
	for (std::int64_t count = 0; count < k_counts_tried; ++count) {
		out.insert(static_cast<std::size_t>(loc::plural_form_of(language, count)));
	}
	return out;
}

edt::strings_exchange::table* edt::strings_exchange::table_for(std::vector<table>& tables, std::string_view base, std::string_view language, const std::string& key)
{
	std::vector<table*> own;
	std::vector<const table*> of_base;
	for (table& each : tables) {
		if (each.language == language) own.push_back(&each);
		else if (each.language == base) of_base.push_back(&each);
	}
	for (table* each : own) {
		if (each->strings.entries.contains(key) || each->strings.unreadable.contains(key)) return each;
	}
	for (std::size_t i = 0; i < of_base.size() && i < own.size(); ++i) {
		if (of_base[i]->strings.entries.contains(key)) return own[i];
	}
	return own.empty() ? nullptr : own.front();
}

std::string edt::strings_exchange::written_text(const table& changed)
{
	loc::string_table_entries only;
	for (const std::string& key : changed.changed) {
		if (const auto found = changed.strings.entries.find(key); found != changed.strings.entries.end()) only.entries.insert(*found);
	}
	const json::value values = desc::json_codec<loc::string_table_entries>::to_json(only);

	std::map<std::string, json::value, std::less<>> sorted;
	if (const json::value* strings = changed.root.if_contains("strings")) {
		for (const auto& member : strings->as_object()) sorted.emplace(member.key(), member.value());
	}
	for (const std::string& key : changed.changed) {
		if (!changed.strings.entries.contains(key) && !changed.strings.unreadable.contains(key)) sorted.erase(key);
	}
	for (const auto& member : values.as_object()) sorted.insert_or_assign(std::string(member.key()), member.value());

	json::object strings;
	for (auto& [key, value] : sorted) strings[key] = std::move(value);
	json::object root = changed.root;
	root["strings"] = std::move(strings);
	const std::vector<std::byte> bytes = res::pretty_json_bytes(json::value(std::move(root)));
	return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

std::string edt::strings_exchange::size_problem(const res::tag& file, const std::string& text)
{
	if (text.size() <= k_desc_file_limit) return {};
	return std::format("{} would be larger than the {} KiB a desc file may be: split the table", shown(file.string()),
		k_desc_file_limit / 1024);
}

std::string edt::strings_exchange::write_tables(const std::vector<changed_table>& files, const table_writer& write)
{
	for (std::size_t i = 0; i < files.size(); ++i) {
		if (write(files[i].file, files[i].text)) continue;
		std::string out = std::format("{} could not be written", files[i].file.string());
		std::string kept;
		for (std::size_t j = 0; j < i; ++j) {
			if (!write(files[j].file, files[j].previous)) kept += " " + files[j].file.string();
		}
		out += kept.empty() ? "; nothing is changed" : "; these files hold the new strings and could not be put back:" + kept;
		return out;
	}
	return {};
}
