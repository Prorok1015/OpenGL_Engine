#include "edt_strings_panel.h"
#include "edt_strings_document.h"
#include "../core/edt_ui_metrics.h"

#include <snk/gui/gui_theme.h>

#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <array>
#include <cfloat>
#include <cctype>
#include <format>
#include <utility>

namespace
{
	constexpr std::array<const char*, loc::k_plural_forms> k_form_names{ "one", "few", "many", "other" };
	constexpr std::size_t k_other = static_cast<std::size_t>(loc::plural_form::other);

	std::string one_line(std::string text)
	{
		for (std::size_t at = text.find('\n'); at != std::string::npos; at = text.find('\n', at)) text.replace(at, 1, "\\n");
		return text;
	}

	// A selectable with `text` over it: its label would end at a "##" of the string.
	bool selectable_text(const char* id, const std::string& text, bool* hovered = nullptr)
	{
		const ImVec2 at = ImGui::GetCursorScreenPos();
		const bool clicked = ImGui::Selectable(id, false, ImGuiSelectableFlags_AllowOverlap);
		// Of the whole cell, not of the text alone.
		if (hovered) *hovered = ImGui::IsItemHovered();
		ImGui::SetCursorScreenPos(at);
		// Moving the cursor back drops the row's baseline: without it the text stands above the key's.
		ImGui::AlignTextToFramePadding();
		ImGui::TextUnformatted(text.c_str());
		return clicked;
	}

	bool contains_ascii_folded(std::string_view text, std::string_view wanted)
	{
		const auto same = [](char a, char b) {
			return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
		};
		return std::search(text.begin(), text.end(), wanted.begin(), wanted.end(), same) != text.end();
	}
}

edt::strings_panel::strings_panel(ports from)
	: panel_base("strings_table", "Strings")
	, m_ports(std::move(from))
{
}

void edt::strings_panel::end_edit()
{
	if (!std::exchange(m_editing, false)) return;
	if (strings_document* document = m_ports.document()) {
		if (std::string why = document->flush(); !why.empty()) m_problem = std::move(why);
	}
}

void edt::strings_panel::on_hidden()
{
	end_edit();
	if (!is_open() && m_ports.document()) m_ports.close();
}

void edt::strings_panel::on_before_begin()
{
	ImGui::SetNextWindowSize(ImVec2(edt::em(900.f), edt::em(560.f)), ImGuiCond_FirstUseEver);
}

void edt::strings_panel::on_render()
{
	strings_document* document = m_ports.document();
	if (!document) {
		if (m_ports.missing && m_ports.missing()) {
			draw_setup();
			return;
		}
		if (ImGui::Button("Open the string tables")) m_problem = m_ports.open();
		if (!m_problem.empty()) ImGui::TextWrapped("%s", m_problem.c_str());
		return;
	}
	if (m_editing && m_edit.generation != document->revision()) {
		// Recorded by a save: the field stays with its cursor. Undone or read again: it goes.
		m_editing = document->model().value(m_edit.language, m_edit.key, m_edit.form).value_or(std::string{}) == m_edit.text;
		m_edit.generation = document->revision();
	}
	draw_toolbar(*document);
	if (m_stale || m_built_generation != document->revision()) rebuild(*document);
	m_edit.drawn = false;
	draw_table(*document);
	// A filter or a fold took the row away.
	if (m_editing && !m_edit.drawn) end_edit();
}

void edt::strings_panel::draw_toolbar(strings_document& document)
{
	ImGui::BeginDisabled(!document.is_dirty());
	if (ImGui::Button("Save")) m_ports.save();
	ImGui::EndDisabled();
	ImGui::SameLine();
	if (ImGui::Button("Add key...")) {
		m_new_key.clear();
		m_new_text.clear();
		m_new_problem.clear();
		m_new_plural = false;
		ImGui::OpenPopup("add_string_key");
	}
	draw_add_key(document);
	ImGui::SameLine();
	const bool asked = m_open_add_in > 0 && --m_open_add_in == 0;
	if (ImGui::Button("Add Language...") || asked) {
		m_language_code.clear();
		m_language_name.clear();
		m_language_problem.clear();
		m_connect.clear();
		ImGui::OpenPopup("add_string_language");
	}
	draw_add_language(document);
	ImGui::SameLine();
	if (ImGui::Button("Languages...")) m_ports.show_manifest();
	ImGui::SameLine();
	if (ImGui::Button("Export CSV...") && m_ports.export_csv) m_ports.export_csv();
	ImGui::SameLine();
	if (ImGui::Button("Import CSV...") && m_ports.import_csv) m_ports.import_csv();
	if (ImGui::Checkbox("Missing only", &m_missing_only)) m_stale = true;
	ImGui::SameLine();
	ImGui::SetNextItemWidth(edt::em(220.0f));
	if (ImGui::InputTextWithHint("##search", "search keys and strings", &m_search)) m_stale = true;
	ImGui::TextDisabled("The text in the scene changes after Save.");
	if (!m_notice.empty()) ImGui::TextColored(colors().info, "%s", m_notice.c_str());

	if (!document.reload_error().empty()) {
		ImGui::TextColored(colors().error, "The string tables were not read again: %s", document.reload_error().c_str());
	}
	if (document.conflicted()) {
		ImGui::TextColored(colors().warning, "A string table changed on disk.");
		ImGui::SameLine();
		if (ImGui::SmallButton("Reload")) m_ports.reload();
		ImGui::SameLine();
		if (ImGui::SmallButton("Keep my edits")) m_ports.keep_edits();
	}
	for (const std::string& why : document.model().refusals()) {
		ImGui::TextColored(colors().warning, "Read only: %s", why.c_str());
	}
	if (!m_problem.empty()) ImGui::TextColored(colors().error, "%s", m_problem.c_str());
}

void edt::strings_panel::draw_add_key(strings_document& document)
{
	if (!ImGui::BeginPopup("add_string_key")) return;
	const std::vector<res::tag> tables = document.model().base_tables();
	ImGui::SetNextItemWidth(edt::em(260.0f));
	ImGui::InputTextWithHint("Key", "menu.play", &m_new_key);
	ImGui::SetNextItemWidth(edt::em(260.0f));
	ImGui::InputTextMultiline("Text", &m_new_text, ImVec2(edt::em(260.0f), ImGui::GetTextLineHeight() * 3.0f));
	ImGui::Checkbox("Plural", &m_new_plural);
	m_new_table = tables.empty() ? 0 : std::min(m_new_table, tables.size() - 1);
	if (tables.size() > 1 && ImGui::BeginCombo("Table", tables[m_new_table].string().c_str())) {
		for (std::size_t i = 0; i < tables.size(); ++i) {
			if (ImGui::Selectable(tables[i].string().c_str(), i == m_new_table)) m_new_table = i;
		}
		ImGui::EndCombo();
	}
	ImGui::BeginDisabled(tables.empty() || m_new_key.empty());
	if (ImGui::Button("Add")) {
		m_new_problem = document.add_key(m_new_key, m_new_text, m_new_plural, tables[m_new_table]);
		if (m_new_problem.empty()) {
			// Shown at once: the person goes on to translate it.
			m_search = m_new_key;
			m_missing_only = false;
			ImGui::CloseCurrentPopup();
		}
	}
	ImGui::EndDisabled();
	if (!m_new_problem.empty()) ImGui::TextColored(colors().error, "%s", m_new_problem.c_str());
	ImGui::EndPopup();
}

bool edt::strings_panel::draw_setup_button(const char* label, const setup_step& step)
{
	bool connect = false;
	ImGui::BeginDisabled(m_language_code.empty() || m_language_name.empty());
	bool pressed = ImGui::Button(label);
	report_item("language/apply");
	ImGui::EndDisabled();
	if (!m_connect.empty()) {
		ImGui::TextColored(colors().warning, "%s is there already.", m_connect.c_str());
		if (ImGui::Button("Connect it")) pressed = connect = true;
		report_item("language/connect");
	}
	if (!m_language_problem.empty()) ImGui::TextColored(colors().error, "%s", m_language_problem.c_str());
	if (!pressed || !step) return false;
	const strings_setup_result result = step(m_language_code, m_language_name, connect);
	m_language_problem = result.error;
	m_connect = result.existing_table.is_valid() ? result.existing_table.string() : std::string{};
	return result.ok();
}

void edt::strings_panel::report_item(const char* name) const
{
	if (!m_ports.on_cell) return;
	const ImVec2 min = ImGui::GetItemRectMin();
	const ImVec2 max = ImGui::GetItemRectMax();
	m_ports.on_cell(name, (min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f);
}

void edt::strings_panel::draw_code_field(const char* label, const char* hint)
{
	ImGui::SetNextItemWidth(edt::em(220.0f));
	if (ImGui::InputTextWithHint(label, hint, &m_language_code)) {
		m_connect.clear();
		m_language_problem.clear();
	}
	report_item("language/code");
}

void edt::strings_panel::draw_setup()
{
	ImGui::TextUnformatted("The project has no localization.");
	if (m_language_code.empty() && m_language_name.empty()) {
		m_language_code = "en";
		m_language_name = "English";
	}
	draw_code_field("Code of the base language", "en, ru, pt-BR");
	ImGui::SetNextItemWidth(edt::em(220.0f));
	ImGui::InputTextWithHint("Name in the language menu", "English", &m_language_name);
	draw_setup_button("Create", m_ports.create);
}

void edt::strings_panel::draw_add_language(strings_document& document)
{
	if (!ImGui::BeginPopup("add_string_language")) return;
	draw_code_field("Code", "de, ru, pt-BR");
	ImGui::SetNextItemWidth(edt::em(220.0f));
	ImGui::InputTextWithHint("Name", "Deutsch", &m_language_name);
	if (document.is_dirty()) {
		ImGui::TextColored(colors().warning, "Save the strings first.");
		ImGui::SameLine();
		if (ImGui::SmallButton("Save##language")) m_ports.save();
	}
	ImGui::BeginDisabled(document.is_dirty());
	const std::string code = m_language_code;
	if (draw_setup_button("Add", m_ports.add_language)) {
		m_notice = m_missing_only ? std::format("'{}' was added. Missing only is on: none of its strings is translated yet.",
			normalized_language_code(code)) : std::format("'{}' was added.", normalized_language_code(code));
		m_stale = true;
		ImGui::CloseCurrentPopup();
	}
	ImGui::EndDisabled();
	ImGui::EndPopup();
}

void edt::strings_panel::rebuild(const strings_document& document)
{
	const strings_model& model = document.model();
	m_rows.clear();
	for (const std::string& key : model.keys()) {
		const std::vector<std::size_t> forms = model.forms(key);
		if (m_missing_only) {
			const bool missing = std::ranges::any_of(m_visible.empty() ? model.languages() : m_visible,
				[&](const std::string& language) { return model.missing(language, key); });
			if (!missing) continue;
		}
		if (!m_search.empty() && !contains_ascii_folded(key, m_search)) {
			const bool in_text = std::ranges::any_of(model.languages(), [&](const std::string& language) {
				return std::ranges::any_of(forms, [&](std::size_t form) {
					const std::optional<std::string> value = model.value(language, key, form);
					return value && contains_ascii_folded(*value, m_search);
				});
			});
			if (!in_text) continue;
		}
		if (!model.plural(key)) {
			m_rows.push_back({ key, k_other, false });
			continue;
		}
		m_rows.push_back({ key, k_other, true });
		if (!m_open_keys.contains(key)) continue;
		for (const std::size_t form : forms) m_rows.push_back({ key, form, false });
	}
	m_built_generation = document.revision();
	m_stale = false;
}

void edt::strings_panel::draw_table(strings_document& document)
{
	const std::vector<std::string>& languages = document.model().languages();
	const int columns = static_cast<int>(languages.size()) + 1;
	constexpr ImGuiTableFlags flags = ImGuiTableFlags_ScrollY | ImGuiTableFlags_ScrollX | ImGuiTableFlags_Borders
		| ImGuiTableFlags_Resizable | ImGuiTableFlags_Hideable | ImGuiTableFlags_RowBg;
	if (!ImGui::BeginTable("strings", columns, flags)) return;
	ImGui::TableSetupScrollFreeze(1, 1);
	ImGui::TableSetupColumn("key", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoHide, edt::em(240.0f));
	for (const std::string& language : languages) {
		ImGui::TableSetupColumn(language.c_str(), ImGuiTableColumnFlags_WidthFixed, edt::em(260.0f));
	}
	ImGui::TableHeadersRow();

	ImGuiListClipper clipper;
	clipper.Begin(static_cast<int>(m_rows.size()));
	while (clipper.Step()) {
		for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
			const row& shown = m_rows[static_cast<std::size_t>(i)];
			ImGui::PushID(shown.key.c_str());
			ImGui::PushID(shown.header ? -1 : static_cast<int>(shown.form));
			ImGui::TableNextRow();
			ImGui::TableSetColumnIndex(0);
			ImGui::AlignTextToFramePadding();
			bool key_hovered = false;
			if (shown.header) {
				const bool open = m_open_keys.contains(shown.key);
				if (selectable_text("##fold", std::format("{} {}", open ? "-" : "+", shown.key), &key_hovered)) {
					if (open) m_open_keys.erase(shown.key);
					else m_open_keys.insert(shown.key);
					m_stale = true;
				}
			} else if (document.model().plural(shown.key)) {
				ImGui::Text("    %s", k_form_names[shown.form]);
			} else {
				ImGui::TextUnformatted(shown.key.c_str());
			}
			if (shown.header ? key_hovered : ImGui::IsItemHovered()) {
				if (const std::string note = document.model().note(shown.key); !note.empty()) ImGui::SetTooltip("%s", note.c_str());
			}
			for (std::size_t column = 0; column < languages.size(); ++column) {
				if (ImGui::TableSetColumnIndex(static_cast<int>(column) + 1)) draw_cell(document, shown, languages[column]);
			}
			ImGui::PopID();
			ImGui::PopID();
		}
	}

	std::vector<std::string> visible;
	for (std::size_t column = 0; column < languages.size(); ++column) {
		if (ImGui::TableGetColumnFlags(static_cast<int>(column) + 1) & ImGuiTableColumnFlags_IsEnabled) {
			visible.push_back(languages[column]);
		}
	}
	if (visible != m_visible) {
		m_visible = std::move(visible);
		m_stale = true;
	}
	ImGui::EndTable();
}

void edt::strings_panel::draw_cell(strings_document& document, const row& shown, const std::string& language)
{
	const strings_model& model = document.model();
	ImGui::PushID(language.c_str());
	if (shown.header) {
		if (model.missing(language, shown.key)) ImGui::TextDisabled("missing forms");
		else ImGui::TextDisabled("%s", one_line(model.value(language, shown.key, k_other).value_or("")).c_str());
	} else if (const std::string locked = document.read_only_reason(language, shown.key);
		!locked.empty() || !model.takes_form(language, shown.key, shown.form)) {
		const std::optional<std::string> text = model.value(language, shown.key, shown.form);
		ImGui::TextDisabled("%s", text ? one_line(*text).c_str() : "-");
		if (!locked.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", locked.c_str());
	} else if (m_editing && m_edit.key == shown.key && m_edit.language == language && m_edit.form == shown.form) {
		m_edit.drawn = true;
		ImGui::PushID(m_session);
		const bool focusing = std::exchange(m_edit.focus, false);
		if (focusing) ImGui::SetKeyboardFocusHere();
		// Enter is a new line, Ctrl+Enter and leaving the field take the text, Esc drops it.
		const bool typed = ImGui::InputTextMultiline("##edit", &m_edit.text, ImVec2(-FLT_MIN, ImGui::GetFrameHeight()));
		const bool dropped = ImGui::IsKeyPressed(ImGuiKey_Escape) && (ImGui::IsItemActive() || ImGui::IsItemDeactivated());
		if (dropped) {
			document.drop_typed();
			m_editing = false;
		} else {
			if (typed) {
				document.type(language, shown.key, shown.form, m_edit.text);
			}
			if (!focusing && ImGui::IsItemDeactivated()) end_edit();
		}
		ImGui::PopID();
	} else {
		const std::optional<std::string> text = model.value(language, shown.key, shown.form);
		const bool mismatched = model.mismatched(language, shown.key, shown.form);
		if (mismatched) ImGui::PushStyleColor(ImGuiCol_Text, colors().warning);
		else if (!text) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
		bool hovered = false;
		const bool clicked = selectable_text("##value", text ? one_line(*text) : std::string{ "-" }, &hovered);
		const ImVec2 cell_min = ImGui::GetItemRectMin();
		if (clicked) {
			const std::string key = shown.key;
			end_edit();
			m_edit = { key, language, shown.form, model.value(language, key, shown.form).value_or(""), true, document.revision(), true };
			m_editing = true;
			++m_session;
		}
		if (mismatched || !text) ImGui::PopStyleColor();
		if (mismatched && hovered) ImGui::SetTooltip("Its {names} are not the ones of the base string");
		if (m_ports.on_cell) {
			m_ports.on_cell(std::format("{}/{}/{}", shown.key, language, shown.form), cell_min.x + edt::em(10.0f),
				cell_min.y + ImGui::GetFrameHeight() * 0.5f);
		}
	}
	ImGui::PopID();
}
