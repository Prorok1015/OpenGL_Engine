#include "edt_font_window_panel.h"
#include "edt_data_document.h"
#include <snk/editor/edt_editor_services.h>
#include <snk/gui/gui_theme.h>
#include <snk/resource/res_system.h>
#include <imgui.h>
#include <format>

edt::font_window_panel::font_window_panel(data_document& document, editor_services& services, document_id id, bool quiet)
	: data_document_panel(document, services, id, quiet)
	, m_model(document.source())
	, m_resources(services.resources())
{
}

std::shared_ptr<const rnd::font_resource> edt::font_window_panel::lookup(const res::tag& tag)
{
	if (!m_resources) return nullptr;
	const std::string key(tag.view());
	m_asked.insert(key);
	auto it = m_handles.find(key);
	if (it == m_handles.end()) {
		it = m_handles.emplace(key, m_resources->require<rnd::font_resource>(tag)).first;
	}
	return it->second.is_ready() ? it->second.get() : nullptr;
}

void edt::font_window_panel::draw_after_fields()
{
	ImGui::Spacing();
	ImGui::SeparatorText("Charset");
	m_asked.clear();
	m_model.update([this](const res::tag& tag) { return lookup(tag); });
	std::erase_if(m_handles, [this](const auto& item) { return !m_asked.contains(item.first); });
	if (!m_model.loaded()) {
		ImGui::TextDisabled("%s", m_resources ? "The font is not loaded (yet): see Problems." : "No resource system.");
		return;
	}
	const font_charset_report& report = m_model.report();
	const gui::theme_semantic_colors& palette = colors();
	ImGui::TextDisabled("The saved file, %zu codepoints in the charset.", report.requested);
	const bool warn = report.missing_count > 0 || report.chain_cut;
	ImGui::PushStyleColor(ImGuiCol_Text, warn ? palette.warning : palette.text_secondary);
	ImGui::TextWrapped("%s", m_model.summary().c_str());
	ImGui::PopStyleColor();
	ImGui::Spacing();
	ImGui::SeparatorText("Fallback chain");
	for (std::size_t i = 0; i < report.chain.size(); ++i) {
		ImGui::BulletText("%s%s", std::string(report.chain[i].view()).c_str(), i == 0 ? "  (this font)" : "");
	}
	for (const std::string& problem : report.chain_problems) {
		ImGui::PushStyleColor(ImGuiCol_Text, palette.warning);
		ImGui::TextWrapped("%s", problem.c_str());
		ImGui::PopStyleColor();
	}
}
