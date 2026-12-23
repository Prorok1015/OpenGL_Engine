#include "edt_font_window_panel.h"
#include "edt_data_document.h"
#include "edt_ui_metrics.h"
#include <snk/editor/edt_editor_services.h>
#include <snk/gui/gui_system.h>
#include <snk/gui/gui_theme.h>
#include <snk/render/rnd_render_system.h>
#include <snk/render/text/rnd_text_services.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/resource/res_system.h>
#include <imgui.h>
#include <algorithm>
#include <format>

edt::font_window_panel::font_window_panel(data_document& document, editor_services& services, document_id id, bool quiet, preview_view view)
	: data_document_panel(document, services, id, quiet)
	, m_model(document.source())
	, m_resources(services.resources())
	, m_view(view)
	, m_samples(document.source())
	, m_stage(services, m_samples, view)
{
	m_stage.set_sky(false);
}

void edt::font_window_panel::on_hidden()
{
	m_stage.park();
	data_document_panel::on_hidden();
}

void edt::font_window_panel::draw_before_fields()
{
	const ImVec4& text = ImGui::GetStyleColorVec4(ImGuiCol_Text);
	m_samples.set_color({ text.x, text.y, text.z, text.w });
	m_stage.update();
	// Resizable from its bottom edge; the fields scroll under it.
	if (ImGui::BeginChild("##preview", ImVec2(0.f, em(220.f)), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeY,
			ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) {
		m_stage.draw_image();
	} else {
		m_stage.park();
	}
	ImGui::EndChild();
	ImGui::TextDisabled("The saved file. A letter no font of the chain has is drawn as a box.");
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

void edt::font_window_panel::draw_atlas()
{
	ImGui::Spacing();
	ImGui::SeparatorText("Glyph atlas");
	const rnd::text_services* text = m_text ? m_text() : nullptr;
	if (!text) {
		ImGui::TextDisabled("There is no glyph atlas in this editor.");
		return;
	}
	const rnd::glyph_atlas& atlas = text->atlas();
	const std::uint32_t pages = atlas.pages();
	ImGui::TextDisabled("%s", font_window_model::atlas_text(pages, atlas.options().page_size, atlas.bytes()).c_str());
	if (pages == 0) return;
	int page = static_cast<int>(m_model.selected_page(pages));
	if (pages > 1) {
		ImGui::SetNextItemWidth(em(180.f));
		if (ImGui::SliderInt("Page", &page, 0, static_cast<int>(pages) - 1, "%d", ImGuiSliderFlags_AlwaysClamp)) {
			m_model.select_page(static_cast<std::uint32_t>(page));
		}
	}
	if (!m_view.render || !m_view.gui) {
		ImGui::TextDisabled("There is no renderer to show the page with.");
		return;
	}
	rnd::texture_manager& textures = m_view.render->get_texture_manager();
	const auto handle = textures.binding(textures.id_of(font_window_model::atlas_page_tag(static_cast<std::uint32_t>(page)))).handle;
	if (!handle) {
		ImGui::TextDisabled("The page has no texture.");
		return;
	}
	const float side = std::min(ImGui::GetContentRegionAvail().x, em(320.f));
	ImGui::Image(m_view.gui->get_backend_interface()->to_imgui(handle), ImVec2(side, side));
}

void edt::font_window_panel::draw_after_fields()
{
	draw_atlas();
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
