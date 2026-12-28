#include "edt_play_breaks_panel.h"
#include "edt_play_session.h"
#include "edt_ui_metrics.h"
#include <snk/gui/gui_theme.h>
#include <misc/cpp/imgui_stdlib.h>
#include <imgui.h>
#include <algorithm>
#include <cstddef>
#include <optional>
#include <utility>

edt::play_breaks_panel::play_breaks_panel(std::function<play_session*()> play)
	: panel_base("play_breaks", "Play Breaks"), m_play(std::move(play))
{
}

void edt::play_breaks_panel::on_before_begin()
{
	ImGui::SetNextWindowSize(ImVec2(edt::em(560.f), edt::em(260.f)), ImGuiCond_FirstUseEver);
}

void edt::play_breaks_panel::on_render()
{
	play_session* play = m_play ? m_play() : nullptr;
	if (!play) {
		ImGui::TextDisabled("Play is not available");
		return;
	}
	if (!m_editing) m_rows = play->breaks().list();
	if (!play->breaks().problem().empty()) {
		ImGui::TextColored(colors().warning, "%s", play->breaks().problem().c_str());
		ImGui::TextDisabled("Changing the list here writes the file over");
	}
	if (!m_error.empty()) ImGui::TextColored(colors().error, "%s", m_error.c_str());
	ImGui::TextDisabled("Play pauses when more entities than this have the component");

	bool changed = false;
	bool editing = false;
	std::optional<std::size_t> removed;
	for (std::size_t i = 0; i < m_rows.size(); ++i) {
		play_break& row = m_rows[i];
		ImGui::PushID(static_cast<int>(i));
		changed |= ImGui::Checkbox("##enabled", &row.enabled);
		ImGui::SameLine();
		ImGui::SetNextItemWidth(edt::em(220.f));
		ImGui::InputTextWithHint("##component", "component, e.g. game.spin", &row.component);
		editing |= ImGui::IsItemActive();
		changed |= ImGui::IsItemDeactivatedAfterEdit();
		ImGui::SameLine();
		int count = static_cast<int>(std::min<std::uint64_t>(row.count, 1000000000));
		ImGui::SetNextItemWidth(edt::em(120.f));
		if (ImGui::InputInt("##count", &count)) row.count = static_cast<std::uint64_t>(std::max(count, 0));
		editing |= ImGui::IsItemActive();
		changed |= ImGui::IsItemDeactivatedAfterEdit();
		ImGui::SameLine();
		if (ImGui::SmallButton("Remove")) removed = i;
		if (!row.component.empty() && !play->knows_component(row.component)) {
			ImGui::SameLine();
			ImGui::TextColored(colors().warning, "no such component: build the module, or check the name");
		}
		ImGui::PopID();
	}
	if (removed) {
		m_rows.erase(m_rows.begin() + static_cast<std::ptrdiff_t>(*removed));
		changed = true;
	}
	if (m_rows.size() < play_breaks::k_max_breaks && ImGui::Button("Add")) {
		m_rows.push_back({});
		changed = true;
	}
	if (changed) m_error = play->breaks().set(m_rows).value_or(std::string{});
	m_editing = editing;
}
