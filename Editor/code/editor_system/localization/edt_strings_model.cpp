#include "edt_strings_model.h"

#include <algorithm>
#include <format>
#include <set>
#include <utility>

namespace
{
	constexpr std::size_t k_other = static_cast<std::size_t>(loc::plural_form::other);

	std::string key_problem(const std::string& key)
	{
		if (key.empty()) return "the key is empty";
		if (std::ranges::any_of(key, [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == '\x7f'; })) {
			return "the key has a line break, a tab or another control character";
		}
		if (key.front() == ' ' || key.back() == ' ') return "the key begins or ends with a space";
		if (key.size() > edt::k_max_new_key) return std::format("the key is longer than {} bytes", edt::k_max_new_key);
		return {};
	}
}

void edt::strings_model::load(strings_exchange::project_tables project, std::vector<res::tag> read_only)
{
	*this = strings_model{};
	m_project = std::move(project);
	m_languages = m_project.languages;
	if (const auto base = std::ranges::find(m_languages, m_project.base); base != m_languages.end()) {
		std::rotate(m_languages.begin(), base, base + 1);
	}
	for (const strings_exchange::table_file& file : m_project.tables) {
		strings_exchange::table read;
		read.refused = strings_exchange::parse_table(m_project, file, read);
		if (read.refused.empty() && std::ranges::find(read_only, file.file) != read_only.end()) {
			read.refused = std::format("{} is not a file of the project to write", strings_exchange::shown(file.file.string()));
		}
		m_saved.push_back(read.strings.entries);
		m_tables.push_back(std::move(read));
	}
}

std::string edt::strings_model::read_only_reason(std::string_view language) const
{
	std::string why = "the manifest names no table of this language";
	for (const strings_exchange::table& each : m_tables) {
		if (each.language != language) continue;
		if (each.refused.empty()) return {};
		why = each.refused;
	}
	return why;
}

const edt::strings_exchange::table* edt::strings_model::target(std::string_view language, const std::string& key) const
{
	// table_for only reads; the tables are not changed through what it gives here.
	auto& tables = const_cast<std::vector<strings_exchange::table>&>(m_tables);
	return strings_exchange::table_for(tables, base(), language, key);
}

std::string edt::strings_model::read_only_reason(std::string_view language, const std::string& key) const
{
	const strings_exchange::table* into = target(language, key);
	if (!into) return "the manifest names no table of this language";
	if (!into->refused.empty()) return into->refused;
	if (into->strings.unreadable.contains(key)) return "the table has an entry of this key it cannot read: fix it in the file";
	return {};
}

std::vector<std::string> edt::strings_model::refusals() const
{
	std::vector<std::string> out;
	for (const strings_exchange::table& each : m_tables) {
		if (!each.refused.empty()) out.push_back(each.refused);
	}
	return out;
}

res::tag edt::strings_model::file_of(std::string_view language, const std::string& key) const
{
	const strings_exchange::table* into = target(language, key);
	return into ? into->file : res::tag{};
}

std::vector<std::string> edt::strings_model::keys() const
{
	std::set<std::string> out;
	for (const strings_exchange::table& each : m_tables) {
		for (const auto& [key, entry] : each.strings.entries) out.insert(key);
		for (const auto& [key, value] : each.strings.unreadable) out.insert(key);
	}
	return { out.begin(), out.end() };
}

bool edt::strings_model::plural(const std::string& key) const
{
	return std::ranges::any_of(m_tables, [&](const strings_exchange::table& each) {
		const auto found = each.strings.entries.find(key);
		return found != each.strings.entries.end() && found->second.plural;
	});
}

std::vector<std::size_t> edt::strings_model::forms(const std::string& key) const
{
	if (!plural(key)) return { k_other };
	std::set<std::size_t> out;
	for (const std::string& language : m_languages) {
		for (std::size_t form = 0; form < loc::k_plural_forms; ++form) {
			if (takes_form(language, key, form)) out.insert(form);
		}
	}
	return { out.begin(), out.end() };
}

bool edt::strings_model::takes_form(std::string_view language, const std::string& key, std::size_t form) const
{
	if (!plural(key)) return form == k_other;
	const loc::string_entry* entry = strings_exchange::entry_of(m_tables, language, key);
	return (entry && entry->forms[form]) || forms_in(language).contains(form);
}

const std::set<std::size_t>& edt::strings_model::forms_in(std::string_view language) const
{
	auto found = m_forms.find(language);
	if (found == m_forms.end()) found = m_forms.emplace(language, strings_exchange::forms_of(language)).first;
	return found->second;
}

std::optional<std::string> edt::strings_model::value(std::string_view language, const std::string& key, std::size_t form) const
{
	const loc::string_entry* entry = strings_exchange::entry_of(m_tables, language, key);
	if (!entry || !entry->forms[form]) return std::nullopt;
	return *entry->forms[form];
}

std::string edt::strings_model::note(const std::string& key) const
{
	for (const strings_exchange::table& each : m_tables) {
		if (each.language != base()) continue;
		if (const auto found = each.notes.find(key); found != each.notes.end()) return found->second;
	}
	return {};
}

bool edt::strings_model::missing(std::string_view language, const std::string& key) const
{
	const loc::string_entry* entry = strings_exchange::entry_of(m_tables, language, key);
	if (!entry) return true;
	if (!plural(key)) return !entry->forms[k_other].has_value();
	return std::ranges::any_of(forms_in(language), [&](std::size_t form) {
		return !entry->forms[form].has_value();
	});
}

bool edt::strings_model::mismatched(std::string_view language, const std::string& key, std::size_t form) const
{
	if (language == base()) return false;
	const std::optional<std::string> text = value(language, key, form);
	const loc::string_entry* source = strings_exchange::entry_of(m_tables, base(), key);
	return text && source && loc::placeholders_of(*text) != loc::placeholders_of(strings_exchange::base_text(*source, form));
}

std::optional<edt::strings_model::change> edt::strings_model::change_for(std::string_view language, const std::string& key,
	std::size_t form, const std::string& text) const
{
	const strings_exchange::table* into = target(language, key);
	const auto found = into->strings.entries.find(key);
	change out;
	out.table = static_cast<std::size_t>(into - m_tables.data());
	out.key = key;
	if (found != into->strings.entries.end()) out.before = found->second;

	loc::string_entry entry = out.before.value_or(loc::string_entry{});
	const loc::string_entry* source = strings_exchange::entry_of(m_tables, base(), key);
	entry.plural = entry.plural || (plural(key) && (form != k_other || !source || source->plural));
	if (text.empty() && language != base()) entry.forms[form].reset();
	else entry.forms[form] = text;

	if (std::ranges::any_of(entry.forms, [](const auto& each) { return each.has_value(); })) out.after = entry;
	if (out.after == out.before) return std::nullopt;
	return out;
}

std::string edt::strings_model::set(std::string_view language, const std::string& key, std::size_t form, const std::string& text)
{
	if (std::string why = read_only_reason(language, key); !why.empty()) return why;
	if (std::optional<change> one = change_for(language, key, form, text)) {
		push({ { std::move(*one) }, std::format("{} ({})", key, language) });
	}
	return {};
}

void edt::strings_model::push(step_record step)
{
	for (const change& each : step.changes) apply(each, each.after);
	m_done.push_back(std::move(step));
	m_undone.clear();
}

std::vector<edt::edited_string> edt::strings_model::unsaved() const
{
	std::vector<edited_string> out;
	for (std::size_t i = 0; i < m_tables.size(); ++i) {
		const strings_exchange::table& each = m_tables[i];
		for (const std::string& key : each.changed) {
			const auto now = each.strings.entries.find(key);
			out.push_back({ each.file, key, saved_entry(i, key),
				now != each.strings.entries.end() ? std::optional{ now->second } : std::nullopt });
		}
	}
	return out;
}

std::optional<edt::edited_string> edt::strings_model::preview(std::string_view language, const std::string& key, std::size_t form,
	const std::string& text) const
{
	if (!read_only_reason(language, key).empty()) return std::nullopt;
	const std::optional<change> one = change_for(language, key, form, text);
	if (!one) return std::nullopt;
	return edited_string{ m_tables[one->table].file, key, saved_entry(one->table, key), one->after };
}

bool edt::strings_model::can_take(const res::tag& file, const std::string& key) const
{
	return std::ranges::any_of(m_tables, [&](const strings_exchange::table& each) {
		return each.file == file && each.refused.empty() && !each.strings.unreadable.contains(key);
	});
}

std::optional<loc::string_entry> edt::strings_model::entry_in(const res::tag& file, const std::string& key) const
{
	for (const strings_exchange::table& each : m_tables) {
		if (each.file != file) continue;
		if (const auto found = each.strings.entries.find(key); found != each.strings.entries.end()) return found->second;
	}
	return std::nullopt;
}

std::string edt::strings_model::language_of(const res::tag& file) const
{
	const auto found = std::ranges::find(m_project.tables, file, &strings_exchange::table_file::file);
	return found != m_project.tables.end() ? found->language : std::string{};
}

std::vector<edt::edited_string> edt::strings_model::restore(const std::vector<edited_string>& edits, const std::string& label)
{
	std::vector<edited_string> refused;
	step_record step{ {}, label };
	std::set<std::pair<std::size_t, std::string>> taken;
	for (const edited_string& edit : edits) {
		const auto found = std::ranges::find_if(m_tables, [&](const strings_exchange::table& each) {
			return each.file == edit.file && each.refused.empty();
		});
		if (found == m_tables.end() || found->strings.unreadable.contains(edit.key)) {
			refused.push_back(edit);
			continue;
		}
		const auto held = found->strings.entries.find(edit.key);
		const std::optional<loc::string_entry> current =
			held != found->strings.entries.end() ? std::optional{ held->second } : std::nullopt;
		if (current == edit.now) continue;
		// A key the table does not have yet is a new one, and is checked as one.
		const std::size_t table = static_cast<std::size_t>(found - m_tables.begin());
		const bool is_new = std::ranges::none_of(m_tables, [&](const strings_exchange::table& each) {
			return each.strings.entries.contains(edit.key);
		});
		if (current != edit.was || (is_new && !key_problem(edit.key).empty()) || !taken.emplace(table, edit.key).second) {
			refused.push_back(edit);
			continue;
		}
		step.changes.push_back({ table, edit.key, current, edit.now });
	}
	if (!step.changes.empty()) push(std::move(step));
	return refused;
}

std::vector<res::tag> edt::strings_model::base_tables() const
{
	std::vector<res::tag> out;
	if (!read_only_reason(base()).empty()) return out;
	for (const strings_exchange::table& each : m_tables) {
		if (each.language == base() && each.refused.empty()) out.push_back(each.file);
	}
	return out;
}

std::string edt::strings_model::add_key(const std::string& key, const std::string& base_text, bool plural_key, const res::tag& table)
{
	if (std::string why = read_only_reason(base()); !why.empty()) return why;
	if (std::string why = key_problem(key); !why.empty()) return why;
	for (const strings_exchange::table& each : m_tables) {
		if (each.strings.entries.contains(key) || each.strings.unreadable.contains(key)) {
			return std::format("{} has this key already", strings_exchange::shown(each.file.string()));
		}
	}
	const auto into = std::ranges::find_if(m_tables, [&](const strings_exchange::table& each) {
		return each.file == table && each.language == base() && each.refused.empty();
	});
	if (into == m_tables.end()) return "no table of the base language";

	loc::string_entry entry;
	entry.plural = plural_key;
	if (plural_key) {
		for (const std::size_t form : strings_exchange::forms_of(base())) entry.forms[form] = base_text;
	} else {
		entry.forms[k_other] = base_text;
	}
	push({ { { static_cast<std::size_t>(into - m_tables.begin()), key, std::nullopt, entry } }, std::format("new key {}", key) });
	return {};
}

void edt::strings_model::apply(const change& step, const std::optional<loc::string_entry>& entry)
{
	strings_exchange::table& into = m_tables[step.table];
	if (entry) into.strings.entries.insert_or_assign(step.key, *entry);
	else into.strings.entries.erase(step.key);
	if (entry == saved_entry(step.table, step.key)) into.changed.erase(step.key);
	else into.changed.insert(step.key);
}

std::optional<loc::string_entry> edt::strings_model::saved_entry(std::size_t table, const std::string& key) const
{
	const auto found = m_saved[table].find(key);
	return found != m_saved[table].end() ? std::optional{ found->second } : std::nullopt;
}

bool edt::strings_model::undo()
{
	if (m_done.empty()) return false;
	for (const change& each : m_done.back().changes) apply(each, each.before);
	m_undone.push_back(std::move(m_done.back()));
	m_done.pop_back();
	return true;
}

bool edt::strings_model::redo()
{
	if (m_undone.empty()) return false;
	for (const change& each : m_undone.back().changes) apply(each, each.after);
	m_done.push_back(std::move(m_undone.back()));
	m_undone.pop_back();
	return true;
}

std::string edt::strings_model::undo_label() const
{
	return m_done.empty() ? std::string{} : m_done.back().label;
}

std::string edt::strings_model::redo_label() const
{
	return m_undone.empty() ? std::string{} : m_undone.back().label;
}

bool edt::strings_model::dirty() const
{
	return std::ranges::any_of(m_tables, [](const strings_exchange::table& each) { return !each.changed.empty(); });
}

bool edt::strings_model::dirty(const res::tag& file) const
{
	return std::ranges::any_of(m_tables, [&](const strings_exchange::table& each) {
		return each.file == file && !each.changed.empty();
	});
}

edt::strings_model::save_plan edt::strings_model::changes() const
{
	save_plan out;
	for (const strings_exchange::table& each : m_tables) {
		if (each.changed.empty()) continue;
		for (const std::string& key : each.changed) {
			const auto entry = each.strings.entries.find(key);
			if (entry != each.strings.entries.end() && !entry->second.forms[k_other]) {
				out.error = std::format("'{}' of {} has forms but no \"other\": fill it or empty the others",
					strings_exchange::shown(key), strings_exchange::shown(each.file.string()));
				return out;
			}
		}
		std::string text = strings_exchange::written_text(each);
		if (out.error = strings_exchange::size_problem(each.file, text); !out.error.empty()) return out;
		out.files.push_back({ each.file, std::move(text), *each.text });
	}
	return out;
}

void edt::strings_model::mark_saved(const std::vector<strings_exchange::changed_table>& files)
{
	for (const strings_exchange::changed_table& written : files) {
		for (std::size_t i = 0; i < m_tables.size(); ++i) {
			strings_exchange::table& each = m_tables[i];
			if (each.file != written.file) continue;
			const auto source = std::ranges::find(m_project.tables, written.file, &strings_exchange::table_file::file);
			source->text = written.text;
			strings_exchange::table read;
			if (strings_exchange::parse_table(m_project, *source, read).empty()) each.root = std::move(read.root);
			m_saved[i] = each.strings.entries;
			each.changed.clear();
		}
	}
}

const std::string* edt::strings_model::file_text(const res::tag& file) const
{
	const auto found = std::ranges::find(m_project.tables, file, &strings_exchange::table_file::file);
	return found != m_project.tables.end() ? &found->text : nullptr;
}

std::vector<res::tag> edt::strings_model::files() const
{
	std::vector<res::tag> out;
	for (const strings_exchange::table_file& each : m_project.tables) out.push_back(each.file);
	return out;
}
