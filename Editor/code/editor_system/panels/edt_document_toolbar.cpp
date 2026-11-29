#include "edt_document_toolbar.h"
#include "edt_ui_colors.h"
#include <snk/gui/gui_theme.h>
#include <imgui.h>
#include <format>
#include <string>

std::optional<edt::toolbar_button_id> edt::draw_document_toolbar(const toolbar_state& state,
	const gui::theme_semantic_colors& colors)
{
	std::optional<toolbar_button_id> pressed;
	bool first = true;
	for (const toolbar_button& button : state.buttons) {
		if (!first) ImGui::SameLine();
		first = false;
		ImGui::PushID(static_cast<int>(button.id));
		const bool marked = button.is_default && button.enabled;
		if (marked) {
			ImGui::PushStyleColor(ImGuiCol_Button, shade(colors.info, 0.5f));
			ImGui::PushStyleColor(ImGuiCol_ButtonHovered, shade(colors.info, 0.65f));
			ImGui::PushStyleColor(ImGuiCol_ButtonActive, shade(colors.info, 0.45f));
		}
		ImGui::BeginDisabled(!button.enabled);
		// The id stays when the label does not ("Save to asset (...)" becomes "(3 users)").
		if (ImGui::Button(std::format("{}###button", button.label).c_str())) pressed = button.id;
		ImGui::EndDisabled();
		if (marked) ImGui::PopStyleColor(3);
		if (!button.hint.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
			ImGui::SetTooltip("%s", button.hint.c_str());
		}
		ImGui::PopID();
	}
	return pressed;
}
