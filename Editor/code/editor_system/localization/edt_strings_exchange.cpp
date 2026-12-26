#include "edt_strings_exchange.h"
#include "edt_strings_csv.h"

#include <snk/resource/res_pretty_json.h>
#include <snk/scene/scn_localization_checks.h>
#include <snk/scene/scn_strings_desc.h>

#include <boost/json.hpp>

#include <algorithm>
#include <array>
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

	// What a cell that began like a formula comes back as, in the English and the Russian Excel.
	constexpr std::array<std::string_view, 16> k_excel_errors{ "#NAME?", "#REF!", "#VALUE!", "#DIV/0!", "#N/A", "#NULL!",
		"#NUM!", "#SPILL!", "#CALC!", "#ИМЯ?", "#ССЫЛКА!", "#ЗНАЧ!", "#ДЕЛ/0!", "#Н/Д", "#ПУСТО!", "#ЧИСЛО!" };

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

	std::string parse_tables(const project_tables& project, std::vector<table>& out)
	{
		for (const edt::strings_exchange::table_file& file : project.tables) {
			boost::system::error_code ec;
			json::value root = json::parse(file.text, ec);
			if (ec || !root.is_object()) return std::format("{} is not a JSON object", file.file.string());
			table read;
			read.language = file.language;
			read.file = file.file;
			read.text = &file.text;
			read.root = std::move(root.as_object());
			if (const json::value* strings = read.root.if_contains("strings");
				strings && !desc::json_codec<loc::string_table_entries>::from_json(read.strings, *strings)) {
				return std::format("{}: \"strings\" is not an object", file.file.string());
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
		if (language == project.base) return std::format("'{}' is the base language: it is edited in its tables", language);
		if (std::ranges::find(project.languages, language) == project.languages.end()) {
			return std::format("the project has no language '{}'", language);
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

edt::strings_exchange::export_result edt::strings_exchange::export_csv(const project_tables& project, std::string_view language)
{
	export_result out;
	if (out.error = language_problem(project, language); !out.error.empty()) return out;
	std::vector<table> tables;
	if (out.error = parse_tables(project, tables); !out.error.empty()) return out;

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
		bool formula = looks_like_formula(note);
		const auto row = [&](std::string_view form, std::string from, std::string to) {
			formula = formula || looks_like_formula(from) || looks_like_formula(to);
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
	}
	out.rows = rows.size() - 1;
	out.csv = write_csv(rows);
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
	if (read.rows.empty() || read.rows.front().size() < 5 || read.rows.front()[0] != "key" || read.rows.front()[1] != "form"
		|| read.rows.front()[2] != "note") {
		plan.error = "the first row is not 'key, form, note, <base>, <language>'";
		return plan;
	}
	const std::string base = read.rows.front()[3];
	plan.language = read.rows.front()[4];
	if (base != project.base) {
		plan.error = std::format("the file was exported from the base '{}', the project's is '{}'", base, project.base);
		return plan;
	}
	if (plan.error = language_problem(project, plan.language); !plan.error.empty()) return plan;
	std::vector<table> tables;
	if (plan.error = parse_tables(project, tables); !plan.error.empty()) return plan;
	if (std::ranges::none_of(tables, [&](const table& each) { return each.language == plan.language; })) {
		plan.error = std::format("the manifest names no table of '{}'", plan.language);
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
		const auto report = [&](std::string_view what) { plan.issues.push_back({ std::string(what), key, form_name }); };

		if (!seen.emplace(key, form_name.empty() ? std::string(k_form_names[k_other]) : form_name).second) {
			report("duplicate_row");
			continue;
		}
		if (value.empty()) continue;
		if (std::ranges::find(k_excel_errors, value) != k_excel_errors.end()) {
			report("excel_error");
			continue;
		}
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
		if (!each.changed.empty()) plan.files.push_back({ each.file, written_text(each), *each.text });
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
