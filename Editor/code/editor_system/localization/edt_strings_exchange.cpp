#include "edt_strings_exchange.h"
#include "edt_strings_csv.h"
#include "../controller/edt_desc_file_commands.h"

#include <snk/common/text_escape.h>

#include <snk/resource/res_pretty_json.h>
#include <snk/scene/scn_localization_checks.h>
#include <snk/scene/scn_strings_desc.h>

#include <boost/json.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <map>
#include <optional>
#include <set>
#include <utility>

namespace json = boost::json;

namespace
{
	using edt::strings_exchange::import_plan;
	using edt::strings_exchange::project_tables;

	constexpr std::array<std::string_view, loc::k_plural_forms> k_form_names{ "one", "few", "many", "other" };
	constexpr std::size_t k_other = static_cast<std::size_t>(loc::plural_form::other);
	// Enough to meet every form the CLDR rules of whole numbers have.
	constexpr std::int64_t k_counts_tried = 200;

	constexpr std::size_t k_shown_bytes = 120;
	// Excel keeps 15 digits and shows fewer of a long number.
	constexpr std::size_t k_long_number = 11;

	std::string shown(std::string_view text)
	{
		return text_escape::escaped_text(text, k_shown_bytes);
	}

	bool is_error_letter(char32_t code)
	{
		return (code >= U'A' && code <= U'Z') || (code >= U'0' && code <= U'9') || code == U'/' || code == U'_'
			|| (code >= 0x400 && code <= 0x42F) || (code >= 0xC0 && code <= 0x17F) || code == 0xA1 || code == 0xBF;
	}

	// What a cell that began like a formula comes back as, in whatever language of Excel or Google Sheets: "#NAME?",
	// "#ERROR!", "#BEZUG!", "#ИМЯ?". The cells are UTF-8 already.
	bool is_spreadsheet_error(std::string_view cell)
	{
		if (cell == "#N/A" || cell == "#Н/Д" || cell == "#NV" || cell == "#N/D") return true;
		if (cell.size() < 3 || cell.front() != '#' || (cell.back() != '!' && cell.back() != '?')) return false;
		const std::string_view inner = cell.substr(1, cell.size() - 2);
		for (std::size_t i = 0; i < inner.size(); ++i) {
			char32_t code = static_cast<unsigned char>(inner[i]);
			if (code >= 0x80) {
				if ((code & 0xE0) != 0xC0 || i + 1 >= inner.size()) return false;
				code = ((code & 0x1F) << 6) | (static_cast<unsigned char>(inner[++i]) & 0x3F);
			}
			if (!is_error_letter(code)) return false;
		}
		return true;
	}

	bool excel_may_rewrite(std::string_view cell)
	{
		if (cell.find_first_of("0123456789") == std::string_view::npos
			|| cell.find_first_not_of("0123456789 .,/:-+%eE") != std::string_view::npos) {
			return false;
		}
		const std::string_view digits = cell.starts_with('-') ? cell.substr(1) : cell;
		const bool whole = !digits.empty() && digits.find_first_not_of("0123456789") == std::string_view::npos;
		return !whole || digits.size() > k_long_number || (digits.size() > 1 && digits.front() == '0');
	}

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

	struct table
	{
		std::string language;
		res::tag file;
		const std::string* text = nullptr;
		json::object root;
		loc::string_table_entries strings;
		std::map<std::string, std::string> notes;
		std::set<std::string> changed;
	};

	// The tables of the base and of `language` only: a broken table of another one is not in the way.
	std::string parse_tables(const project_tables& project, std::string_view language, std::vector<table>& out)
	{
		for (const edt::strings_exchange::table_file& file : project.tables) {
			if (file.language != project.base && file.language != language) continue;
			if (std::ranges::count(project.tables, file.file, &edt::strings_exchange::table_file::file) > 1) {
				return std::format("{} is named more than once by the manifest: a table is of one language",
					shown(file.file.string()));
			}
			if (!file.error.empty()) return shown(file.error);
			boost::system::error_code ec;
			json::value root = json::parse(file.text, ec);
			if (ec || !root.is_object()) return std::format("{} is not a JSON object", shown(file.file.string()));
			if (has_infinite_number(root)) return std::format("{} holds a number too large", shown(file.file.string()));
			if (root.as_object().contains("__parent")) {
				return std::format("{} has a __parent: the strings it inherits would be lost or copied", shown(file.file.string()));
			}
			table read;
			read.language = file.language;
			read.file = file.file;
			read.text = &file.text;
			read.root = std::move(root.as_object());
			if (const json::value* strings = read.root.if_contains("strings");
				strings && !desc::json_codec<loc::string_table_entries>::from_json(read.strings, *strings)) {
				return std::format("{}: \"strings\" is not an object", shown(file.file.string()));
			}
			if (const json::value* notes = read.root.if_contains("notes"); notes && notes->is_object()) {
				for (const auto& note : notes->as_object()) {
					if (note.value().is_string()) read.notes.emplace(note.key(), note.value().as_string().c_str());
				}
			}
			out.push_back(std::move(read));
		}
		return {};
	}

	// The first table of `language` that has the key, as the lookup takes it.
	const loc::string_entry* entry_of(const std::vector<table>& tables, std::string_view language, const std::string& key)
	{
		for (const table& each : tables) {
			if (each.language != language) continue;
			if (const auto found = each.strings.entries.find(key); found != each.strings.entries.end()) return &found->second;
		}
		return nullptr;
	}

	std::string text_of(const loc::string_entry* entry, std::size_t form)
	{
		return entry && entry->forms[form] ? edt::with_unix_newlines(*entry->forms[form]) : std::string{};
	}

	std::string base_text(const loc::string_entry& entry, std::size_t form)
	{
		return text_of(&entry, entry.forms[form] ? form : k_other);
	}

	std::set<std::size_t> forms_of(std::string_view language)
	{
		std::set<std::size_t> out{ k_other };
		for (std::int64_t count = 0; count < k_counts_tried; ++count) {
			out.insert(static_cast<std::size_t>(loc::plural_form_of(language, count)));
		}
		return out;
	}

	bool looks_like_formula(std::string_view cell)
	{
		return !cell.empty() && std::string_view("=+-@").find(cell.front()) != std::string_view::npos;
	}

	std::string language_problem(const project_tables& project, std::string_view language)
	{
		if (language == project.base) return std::format("'{}' is the base language: it is edited in its tables", shown(language));
		if (std::ranges::find(project.languages, language) == project.languages.end()) {
			return std::format("the project has no language '{}'", shown(language));
		}
		return {};
	}

	table* table_for(std::vector<table>& tables, std::string_view base, std::string_view language, const std::string& key)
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

	std::string written_text(const table& changed)
	{
		loc::string_table_entries only;
		for (const std::string& key : changed.changed) only.entries.emplace(key, changed.strings.entries.at(key));
		const json::value values = desc::json_codec<loc::string_table_entries>::to_json(only);

		std::map<std::string, json::value, std::less<>> sorted;
		if (const json::value* strings = changed.root.if_contains("strings")) {
			for (const auto& member : strings->as_object()) sorted.emplace(member.key(), member.value());
		}
		for (const auto& member : values.as_object()) sorted.insert_or_assign(std::string(member.key()), member.value());

		json::object strings;
		for (auto& [key, value] : sorted) strings[key] = std::move(value);
		json::object root = changed.root;
		root["strings"] = std::move(strings);
		const std::vector<std::byte> bytes = res::pretty_json_bytes(json::value(std::move(root)));
		return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
	}

	void report_checks(const std::vector<table>& tables, const std::string& base, const std::set<std::string>& touched,
		import_plan& plan)
	{
		std::vector<loc::checked_table> checked;
		for (const table& each : tables) checked.push_back({ each.language, each.file.string(), &each.strings });
		for (const loc::finding& found : loc::check_tables(base, checked)) {
			const bool placeholders = found.kind == loc::finding_kind::placeholders;
			if (found.language != plan.language || (!placeholders && found.kind != loc::finding_kind::missing_form)) continue;
			for (const std::string& key : found.keys) {
				if (touched.contains(key)) plan.issues.push_back({ placeholders ? "placeholders" : "missing_form", key, {} });
			}
		}
	}
}

bool edt::strings_exchange::was_skipped(const issue& found)
{
	return found.what != "base_changed" && found.what != "placeholders" && found.what != "missing_form";
}

edt::strings_exchange::export_result edt::strings_exchange::export_csv(const project_tables& project, std::string_view language)
{
	export_result out;
	if (out.error = language_problem(project, language); !out.error.empty()) return out;
	std::vector<table> tables;
	if (out.error = parse_tables(project, language, tables); !out.error.empty()) return out;

	std::map<std::string, std::pair<const loc::string_entry*, std::string>> keys;
	for (const table& each : tables) {
		if (each.language != project.base) continue;
		for (const auto& [key, entry] : each.strings.entries) {
			const auto note = each.notes.find(key);
			keys.try_emplace(key, &entry, note != each.notes.end() ? note->second : std::string{});
		}
	}

	csv_rows rows{ { "key", "form", "note", project.base, std::string(language) } };
	for (const auto& [key, source] : keys) {
		const auto& [base, note] = source;
		const loc::string_entry* target = entry_of(tables, language, key);
		const bool plural = base->plural || (target && target->plural);
		bool formula = looks_like_formula(key) || looks_like_formula(note);
		bool rewritten = excel_may_rewrite(note);
		const auto row = [&](std::string_view form, std::string from, std::string to) {
			formula = formula || looks_like_formula(from) || looks_like_formula(to);
			rewritten = rewritten || excel_may_rewrite(from) || excel_may_rewrite(to);
			rows.push_back({ key, std::string(form), note, std::move(from), std::move(to) });
		};
		if (!plural) {
			row("", base_text(*base, k_other), text_of(target, k_other));
		} else {
			std::set<std::size_t> forms = forms_of(language);
			for (std::size_t form = 0; target && form < loc::k_plural_forms; ++form) {
				if (target->forms[form]) forms.insert(form);
			}
			for (const std::size_t form : forms) row(k_form_names[form], base_text(*base, form), text_of(target, form));
		}
		if (formula) out.formula_keys.push_back(key);
		if (rewritten) out.rewritten_keys.push_back(key);
	}
	out.rows = rows.size() - 1;
	out.csv = write_csv(rows);
	out.too_large = out.csv.size() > k_max_csv_bytes || rows.size() > k_max_csv_rows;
	return out;
}

edt::strings_exchange::import_plan edt::strings_exchange::plan_import(const project_tables& project, std::string_view csv)
{
	import_plan plan;
	parsed_csv read = parse_csv(csv);
	if (!read.error.empty()) {
		plan.error = std::move(read.error);
		return plan;
	}
	if (!read.rows.empty()) {
		while (!read.rows.front().empty() && read.rows.front().back().empty()) read.rows.front().pop_back();
	}
	if (!read.rows.empty() && read.rows.front().size() > 5) {
		plan.error = std::format("the first row has an extra column '{}'", shown(read.rows.front()[5]));
		return plan;
	}
	if (read.rows.empty() || read.rows.front().size() != 5 || read.rows.front()[0] != "key" || read.rows.front()[1] != "form"
		|| read.rows.front()[2] != "note") {
		plan.error = "the first row is not 'key, form, note, <base>, <language>'";
		return plan;
	}
	const std::string base = read.rows.front()[3];
	plan.language = read.rows.front()[4];
	if (base != project.base) {
		plan.error = std::format("the file was exported from the base '{}', the project's is '{}'", shown(base), shown(project.base));
		return plan;
	}
	if (plan.error = language_problem(project, plan.language); !plan.error.empty()) return plan;
	std::vector<table> tables;
	if (plan.error = parse_tables(project, plan.language, tables); !plan.error.empty()) return plan;
	if (std::ranges::none_of(tables, [&](const table& each) { return each.language == plan.language; })) {
		plan.error = std::format("the manifest names no table of '{}'", shown(plan.language));
		return plan;
	}

	std::set<std::pair<std::string, std::string>> seen;
	std::set<std::string> touched;
	std::map<std::pair<table*, std::string>, std::optional<loc::string_entry>> before;
	for (std::size_t i = 1; i < read.rows.size(); ++i) {
		std::vector<std::string>& cells = read.rows[i];
		cells.resize(std::max<std::size_t>(cells.size(), 5));
		if (std::ranges::all_of(cells, &std::string::empty)) continue;
		const std::string& key = cells[0];
		const std::string& form_name = cells[1];
		const std::string& value = cells[4];
		const auto report = [&](std::string_view what) { plan.issues.push_back({ std::string(what), key, form_name, i + 1 + read.skipped_lines }); };

		if (std::any_of(cells.begin() + 5, cells.end(), [](const std::string& cell) { return !cell.empty(); })) {
			report("extra_cells");
			continue;
		}
		if (value.empty()) continue;
		const loc::string_entry* source = entry_of(tables, project.base, key);
		if (!source) {
			report("unknown_key");
			continue;
		}
		std::size_t form = k_other;
		if (!form_name.empty()) {
			const auto found = std::ranges::find(k_form_names, form_name);
			if (found == k_form_names.end()) {
				report("bad_form");
				continue;
			}
			form = static_cast<std::size_t>(found - k_form_names.begin());
		}
		table* into = table_for(tables, project.base, plan.language, key);
		if (into->strings.unreadable.contains(key)) {
			report("unreadable_entry");
			continue;
		}
		// "#1!" may be a real string: what looks like an error is taken when a table already says it.
		const loc::string_entry* translated = entry_of(tables, plan.language, key);
		if (is_spreadsheet_error(value) && value != text_of(translated, form) && value != base_text(*source, form)) {
			report("excel_error");
			continue;
		}
		if (!seen.emplace(key, std::string(k_form_names[form])).second) {
			report("duplicate_row");
			continue;
		}
		if (!cells[3].empty() && cells[3] != base_text(*source, form)) report("base_changed");

		const auto current = into->strings.entries.find(key);
		const bool present = current != into->strings.entries.end();
		if (present && current->second.forms[form] && with_unix_newlines(*current->second.forms[form]) == value) continue;
		before.try_emplace({ into, key }, present ? std::optional{ current->second } : std::nullopt);
		loc::string_entry& entry = into->strings.entries[key];
		entry.forms[form] = value;
		entry.plural = entry.plural || (!form_name.empty() && (source->plural || form != k_other));
		into->changed.insert(key);
		touched.insert(key);
	}

	for (const auto& [where, previous] : before) {
		const auto& [into, key] = where;
		if (into->strings.entries.at(key).forms[k_other]) continue;
		plan.issues.push_back({ "needs_other", key, std::string(k_form_names[k_other]) });
		if (previous) into->strings.entries[key] = *previous;
		else into->strings.entries.erase(key);
		into->changed.erase(key);
		touched.erase(key);
	}

	report_checks(tables, project.base, touched, plan);
	plan.changed_keys = touched.size();
	for (const table& each : tables) {
		if (each.changed.empty()) continue;
		std::string text = written_text(each);
		if (text.size() > k_desc_file_limit) {
			plan.error = std::format("{} would be larger than the {} KiB a desc file may be: split the table",
				shown(each.file.string()), k_desc_file_limit / 1024);
			plan.files.clear();
			return plan;
		}
		plan.files.push_back({ each.file, std::move(text), *each.text });
	}
	return plan;
}

std::string edt::strings_exchange::write_tables(const import_plan& plan, const table_writer& write)
{
	for (std::size_t i = 0; i < plan.files.size(); ++i) {
		if (write(plan.files[i].file, plan.files[i].text)) continue;
		std::string out = std::format("{} could not be written", plan.files[i].file.string());
		std::string kept;
		for (std::size_t j = 0; j < i; ++j) {
			if (!write(plan.files[j].file, plan.files[j].previous)) kept += " " + plan.files[j].file.string();
		}
		out += kept.empty() ? "; nothing is changed" : "; these files hold the imported strings and could not be put back:" + kept;
		return out;
	}
	return {};
}
