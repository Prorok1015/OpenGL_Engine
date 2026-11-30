#include "edt_search_popup.h"
#include "edt_ui_metrics.h"

#include <snk/gui/gui_theme.h>
#include <imgui.h>

#include <algorithm>
#include <cstring>
#include <optional>

namespace
{
	constexpr const char* k_popup_id = "editor_search";

	std::string path_text(const edt::search_result& result)
	{
		std::string text;
		for (const std::string& part : result.path) {
			if (!text.empty()) text += " > ";
			text += part;
		}
		return text;
	}

	bool navigable(const edt::search_hit& hit)
	{
		return hit.result.kind != edt::search_kind::notice && (!hit.result.command.empty() || static_cast<bool>(hit.result.reveal));
	}

	constexpr double k_refresh_seconds = 0.25;

	bool opens_a_window(edt::search_kind kind)
	{
		return kind == edt::search_kind::panel || kind == edt::search_kind::setting;
	}

	const std::string& window_of(const edt::search_hit& hit)
	{
		return hit.result.kind == edt::search_kind::panel || hit.result.path.empty() ? hit.result.title : hit.result.path.front();
	}
}

edt::search_popup::search_popup(ports from)
	: m_ports(std::move(from))
{
}

const char* edt::search_popup::kind_heading(search_kind kind)
{
	switch (kind) {
	case search_kind::command: return "Commands";
	case search_kind::panel: return "Windows";
	case search_kind::setting: return "Settings";
	case search_kind::field: return "Fields";
	case search_kind::asset: return "Assets";
	case search_kind::object: return "Scene";
	case search_kind::notice: return "Not searched";
	}
	return "";
}

std::vector<edt::search_hit> edt::search_popup::group_by_kind(std::vector<search_hit> hits)
{
	std::stable_sort(hits.begin(), hits.end(), [](const search_hit& a, const search_hit& b) { return a.result.kind < b.result.kind; });
	return hits;
}

void edt::search_popup::open()
{
	if (m_open) return;
	m_open_requested = true;
}

void edt::search_popup::set_text(std::string_view text)
{
	const std::size_t size = std::min(text.size(), m_text.size() - 1);
	std::memcpy(m_text.data(), text.data(), size);
	m_text[size] = '\0';
	refresh(false);
}

void edt::search_popup::refresh(bool keep_selection)
{
	std::string kept_source, kept_id;
	if (keep_selection && m_selected < m_hits.size()) {
		kept_source = m_hits[m_selected].source;
		kept_id = m_hits[m_selected].result.id;
	}
	m_hits = group_by_kind(m_ports.index.query(m_text.data()));
	m_selected = 0;
	bool found = false;
	for (std::size_t i = 0; i < m_hits.size() && !kept_id.empty(); ++i) {
		if (m_hits[i].source == kept_source && m_hits[i].result.id == kept_id) {
			m_selected = i;
			found = true;
			break;
		}
	}
	while (!found && m_selected < m_hits.size() && !navigable(m_hits[m_selected])) ++m_selected;
	if (m_selected >= m_hits.size()) m_selected = 0;
	if (!keep_selection) m_message.clear();
}

void edt::search_popup::move_selection(int step)
{
	const int count = static_cast<int>(m_hits.size());
	if (count == 0) return;
	int next = static_cast<int>(m_selected);
	for (int tries = 0; tries < count; ++tries) {
		next = (next + step + count) % count;
		if (navigable(m_hits[static_cast<std::size_t>(next)])) {
			m_selected = static_cast<std::size_t>(next);
			m_scroll_to_selected = true;
			return;
		}
	}
}

bool edt::search_popup::choose(const search_hit& hit)
{
	m_message.clear();
	bool done = false;
	if (!hit.result.command.empty()) {
		done = m_ports.run_command && m_ports.run_command(hit.result.command);
	} else if (hit.result.reveal) {
		done = hit.result.reveal();
	}
	if (!done) {
		m_message = "Could not go to \"" + hit.result.title + "\"";
		return false;
	}
	if (opens_a_window(hit.result.kind)) {
		m_focus_window = window_of(hit);
		m_focus_frames = 2;
	}
	return true;
}

void edt::search_popup::draw()
{
	if (m_focus_frames > 0 && !m_focus_window.empty()) {
		ImGui::SetWindowFocus(m_focus_window.c_str());
		if (--m_focus_frames == 0) m_focus_window.clear();
	}
	if (m_open_requested) {
		m_open_requested = false;
		m_text.fill('\0');
		refresh(false);
		m_next_refresh = ImGui::GetTime() + k_refresh_seconds;
		m_focus_input = true;
		ImGui::OpenPopup(k_popup_id);
	}
	const ImGuiViewport* viewport = ImGui::GetMainViewport();
	ImGui::SetNextWindowPos(ImVec2(viewport->GetCenter().x, viewport->Pos.y + viewport->Size.y * 0.2f), ImGuiCond_Always, ImVec2(0.5f, 0.f));
	ImGui::SetNextWindowSize(ImVec2(em(560.f), 0.f), ImGuiCond_Always);
	m_open = ImGui::BeginPopup(k_popup_id, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize);
	if (!m_open) return;

	if (ImGui::IsKeyPressed(ImGuiKey_Escape)) {
		ImGui::CloseCurrentPopup();
		ImGui::EndPopup();
		return;
	}
	if (m_text[0] != '\0' && ImGui::GetTime() >= m_next_refresh) {
		m_next_refresh = ImGui::GetTime() + k_refresh_seconds;
		refresh(true);
	}
	const gui::theme_semantic_colors& colors = m_ports.colors();
	if (m_focus_input) {
		ImGui::SetKeyboardFocusHere();
		m_focus_input = false;
	}
	ImGui::SetNextItemWidth(-1.f);
	if (ImGui::InputTextWithHint("##query", "Search commands, windows, settings, assets, objects", m_text.data(), m_text.size())) {
		refresh(false);
	}
	if (ImGui::IsKeyPressed(ImGuiKey_DownArrow)) move_selection(1);
	if (ImGui::IsKeyPressed(ImGuiKey_UpArrow)) move_selection(-1);
	std::optional<std::size_t> picked;
	if ((ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter)) && m_selected < m_hits.size()
		&& navigable(m_hits[m_selected])) {
		picked = m_selected;
	}

	if (!m_message.empty()) ImGui::TextColored(colors.warning, "%s", m_message.c_str());
	if (m_hits.empty() && m_text[0] != '\0') ImGui::TextColored(colors.text_secondary, "Nothing found");
	if (!m_hits.empty() && ImGui::BeginChild("##results", ImVec2(0.f, em(320.f)), ImGuiChildFlags_None)) {
		std::optional<search_kind> heading;
		for (std::size_t i = 0; i < m_hits.size(); ++i) {
			const search_result& result = m_hits[i].result;
			if (heading != result.kind) {
				heading = result.kind;
				ImGui::TextColored(colors.text_secondary, "%s", kind_heading(result.kind));
			}
			ImGui::PushID(static_cast<int>(i));
			if (result.kind == search_kind::notice) {
				ImGui::TextDisabled("%s", result.title.c_str());
			} else {
				const bool selected = i == m_selected;
				const bool can_go = navigable(m_hits[i]);
				const float row_x = ImGui::GetCursorPosX();
				if (ImGui::Selectable(result.title.c_str(), selected, can_go ? ImGuiSelectableFlags_None : ImGuiSelectableFlags_Disabled)) picked = i;
				if (!can_go && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Not navigable yet");
				if (selected && m_scroll_to_selected) ImGui::SetScrollHereY();
				if (const std::string path = path_text(result); !path.empty()) {
					ImGui::SameLine(row_x + ImGui::CalcTextSize(result.title.c_str()).x + em(12.f));
					ImGui::TextColored(colors.text_secondary, "%s", path.c_str());
				}
			}
			ImGui::PopID();
		}
		m_scroll_to_selected = false;
	}
	if (!m_hits.empty()) ImGui::EndChild();

	if (picked) {
		const search_hit hit = m_hits[*picked];
		if (choose(hit)) ImGui::CloseCurrentPopup();
	}
	ImGui::EndPopup();
}
