#include "edt_sound_window_panel.h"
#include "edt_data_document.h"
#include "edt_sound_player_ui.h"
#include "edt_ui_metrics.h"
#include <snk/desc/desc_system.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/gui/gui_theme.h>
#include <boost/json/value.hpp>
#include <imgui.h>
#include <cstddef>
#include <format>
#include <string>
#include <string_view>
#include <utility>

namespace
{
	std::string file_name(const res::tag& file)
	{
		const std::string_view path = file.relative();
		return std::string(path.substr(path.rfind('/') + 1));
	}

	void draw_file_facts(const edt::sound_window_model& model, std::size_t index, const gui::theme_semantic_colors& colors)
	{
		if (const std::string& error = model.file_error(index); !error.empty()) {
			ImGui::PushStyleColor(ImGuiCol_Text, colors.error);
			ImGui::TextWrapped("%s", error.c_str());
			ImGui::PopStyleColor();
			return;
		}
		ImGui::TextDisabled("%s", model.format_text(index).c_str());
		if (const std::string size = model.size_text(index); !size.empty()) ImGui::TextDisabled("%s", size.c_str());
	}
}

edt::sound_window_panel::sound_window_panel(data_document& document, editor_services& services, sound_preview& preview,
	res::resource_system& resources, document_id id, bool quiet)
	: data_document_panel(document, services, id, quiet)
	, m_sound_document(document)
	, m_sound_services(services)
	, m_model(preview, resources, get_id())
{
}

void edt::sound_window_panel::take_edits()
{
	desc::desc_system* descs = m_sound_services.descs();
	if (!descs || m_taken == m_sound_document.generation()) return;
	m_taken = m_sound_document.generation();
	const boost::json::value shown = m_sound_document.shown();
	if (!shown.is_object()) return;
	aud::sound_desc sound;
	sound.deserialize(*descs, shown.get_object());
	m_model.set_sound(std::move(sound));
}

void edt::sound_window_panel::draw_before_fields()
{
	take_edits();
	m_model.update();
	const auto& files = m_model.files();
	if (files.size() > 1) {
		ImGui::SetNextItemWidth(em(260.f));
		if (ImGui::BeginCombo("File", file_name(files[m_model.selected()]).c_str())) {
			for (std::size_t i = 0; i < files.size(); ++i) {
				ImGui::PushID(static_cast<int>(i));
				if (ImGui::Selectable(file_name(files[i]).c_str(), i == m_model.selected())) m_model.select(i);
				ImGui::PopID();
			}
			ImGui::EndCombo();
		}
	}
	if (draw_sound_player(m_model.status(), m_model.refusal(), colors(), m_model.probe(), "window")) m_model.toggle();
	ImGui::TextDisabled("With the values below, saved or not. The player's volumes do not count; a volume above 1 is heard as 1.");
	ImGui::Separator();
}

void edt::sound_window_panel::draw_after_fields()
{
	ImGui::Spacing();
	ImGui::SeparatorText("Files");
	for (std::size_t i = 0; i < m_model.files().size(); ++i) {
		ImGui::BulletText("%s", file_name(m_model.files()[i]).c_str());
		ImGui::Indent();
		draw_file_facts(m_model, i, colors());
		ImGui::Unindent();
	}
}

edt::sound_file_panel::sound_file_panel(const std::string& id, const res::tag& file, sound_preview& preview, res::resource_system& resources)
	: panel_base(id, std::format("{} (read-only)###{}", file_name(file), id))
	, m_model(preview, resources, id)
{
	m_model.set_file(file);
}

void edt::sound_file_panel::on_before_begin()
{
	ImGui::SetNextWindowSize(em(ImVec2(420.f, 150.f)), ImGuiCond_FirstUseEver);
	if (std::exchange(m_focus, false)) ImGui::SetNextWindowFocus();
}

void edt::sound_file_panel::on_hidden()
{
	if (!is_open() && m_on_close) m_on_close();
}

void edt::sound_file_panel::on_render()
{
	m_model.update();
	ImGui::TextDisabled("%s", std::string(m_model.files().front().view()).c_str());
	if (draw_sound_player(m_model.status(), m_model.refusal(), colors(), m_model.probe(), "file")) m_model.toggle();
	draw_file_facts(m_model, 0, colors());
}
