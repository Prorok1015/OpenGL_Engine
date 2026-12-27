#include "edt_sound_player_ui.h"
#include "edt_sound_window_model.h"
#include "edt_ui_metrics.h"
#include "edt_ui_probe_imgui.h"
#include <snk/gui/gui_theme.h>
#include <snk/gui/gui_ui_font.h>
#include <imgui.h>
#include <format>
#include <string>

bool edt::draw_sound_player(const sound_preview::status& now, const std::string& refusal, const gui::theme_semantic_colors& colors,
	ui_probe* probe, std::string_view place)
{
	const bool active = now.active();
	const char* text = active ? "Stop" : "Play";
	const char* icon = active ? gui::icon::stop : gui::icon::play;
	const std::string label = gui::ui_font_has_icons() ? std::format("{} {}###listen", icon, text) : std::format("{}###listen", text);
	const bool off = !active && !refusal.empty();
	ImGui::BeginDisabled(off);
	const bool pressed = ImGui::Button(label.c_str(), ImVec2(em(70.f), 0.f));
	ImGui::EndDisabled();
	probe_last_item(probe, "sound_player", place);
	if (off && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("%s", refusal.c_str());

	ImGui::SameLine();
	const double length = now.sound.length_seconds;
	const float played = length > 0.0 ? static_cast<float>(now.sound.position_seconds / length) : 0.f;
	std::string position;
	if (now.sound.state == aud::preview_state::loading) position = "loading...";
	if (now.sound.state == aud::preview_state::playing) position = sound_position_text(now.sound.position_seconds, length);
	ImGui::ProgressBar(played, ImVec2(-FLT_MIN, 0.f), position.c_str());

	if (!now.error.empty()) {
		ImGui::PushStyleColor(ImGuiCol_Text, colors.error);
		ImGui::TextWrapped("%s", now.error.c_str());
		ImGui::PopStyleColor();
	}
	if (now.sound.damaged) {
		ImGui::PushStyleColor(ImGuiCol_Text, colors.warning);
		ImGui::TextWrapped("A part of the file is damaged: it is skipped.");
		ImGui::PopStyleColor();
	}
	return pressed;
}
