#include "edt_prefab_create_window.h"
#include <snk/gui/gui_theme.h>
#include <imgui.h>
#include <algorithm>
#include <vector>

namespace
{
	bool text_field(const char* label, const std::string& shown, std::string& out)
	{
		std::vector<char> buffer(std::max<std::size_t>(shown.size() + 64, 256), '\0');
		std::copy(shown.begin(), shown.end(), buffer.begin());
		const bool entered = ImGui::InputText(label, buffer.data(), buffer.size(), ImGuiInputTextFlags_EnterReturnsTrue);
		out = buffer.data();
		return entered;
	}
}

void edt::prefab_create_window::open(std::string folder, std::string name, prefab_create_form::check_fn check, prefab_create_form::submit_fn submit)
{
	m_form.open(std::move(folder), std::move(name), std::move(check), std::move(submit));
	m_requested = true;
}

void edt::prefab_create_window::draw(const gui::theme_semantic_colors& colors)
{
	if (m_requested) {
		ImGui::OpenPopup(m_title);
		m_requested = false;
	}
	if (!ImGui::BeginPopupModal(m_title, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
	std::string typed;
	if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
	bool entered = text_field("Name", m_form.name(), typed);
	m_form.set_name(std::move(typed));
	entered |= text_field("Folder", m_form.folder(), typed);
	m_form.set_folder(std::move(typed));
	ImGui::TextDisabled(".prefab.desc is added; the folder is below res://");
	if (!m_note.empty()) ImGui::TextDisabled("%s", m_note.c_str());
	for (const std::string* text : { &m_form.problem(), &m_form.error() }) {
		if (text->empty()) continue;
		ImGui::PushStyleColor(ImGuiCol_Text, colors.error);
		ImGui::TextWrapped("%s", text->c_str());
		ImGui::PopStyleColor();
	}
	ImGui::BeginDisabled(!m_form.can_submit());
	const bool clicked = ImGui::Button("Create");
	ImGui::EndDisabled();
	if ((clicked || entered) && m_form.submit()) ImGui::CloseCurrentPopup();
	ImGui::SameLine();
	if (ImGui::Button("Cancel") || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
	ImGui::EndPopup();
}
