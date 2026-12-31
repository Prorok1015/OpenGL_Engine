#include "edt_project_settings_panel.h"
#include "../assets/edt_asset_picker.h"
#include "edt_ui_metrics.h"
#include <snk/gui/gui_theme.h>

#include <boost/json.hpp>
#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>

namespace
{
	constexpr double k_follow_seconds = 1.0;
	constexpr std::uint32_t k_pipeline_field = 1;
	constexpr std::uint32_t k_start_level_field = 2;
	constexpr const char* k_classic_note = "Light is computed as in earlier versions; the project looks the same.";
	constexpr const char* k_linear_note = "Light and transparency add up correctly and bright places stop washing out. "
		"The scene will look different, so lights may need retuning.";
}

edt::project_settings_panel::project_settings_panel(project_settings::ports ports, catalog_getter catalog)
	: panel_base("project_settings", "Project Settings")
	, m_model(std::move(ports))
	, m_catalog(std::move(catalog))
{
}

void edt::project_settings_panel::on_before_begin()
{
	ImGui::SetNextWindowSize(ImVec2(em(520.f), em(280.f)), ImGuiCond_FirstUseEver);
}

void edt::project_settings_panel::on_render()
{
	const double now = ImGui::GetTime();
	if (ImGui::IsWindowAppearing()) {
		m_model.open();
		m_message.clear();
		m_custom_wanted = false;
		m_read_at = now;
	} else if (now - m_read_at >= k_follow_seconds) {
		m_model.follow_disk();
		m_read_at = now;
	}

	const project_settings::state& state = m_model.view();
	if (!state.error.empty()) {
		drop_dragged_bloom();
		ImGui::TextWrapped("%s", state.error.c_str());
		return;
	}
	draw_game_version();
	draw_start_level();
	draw_lighting();
	if (!m_message.empty()) {
		ImGui::TextColored(colors().warning, "%s", m_message.c_str());
	}
}

void edt::project_settings_panel::draw_game_version()
{
	const project_settings::state& state = m_model.view();
	ImGui::SeparatorText("Game");
	if (!m_version_edited) m_version = state.game_version;
	ImGui::SetNextItemWidth(em(120.f));
	ImGui::InputTextWithHint("Version", "none", &m_version);
	m_version_edited = ImGui::IsItemActive();
	if (ImGui::IsItemDeactivatedAfterEdit() && m_version != state.game_version) {
		m_message = m_model.set_game_version(m_version);
	}
	if (ImGui::IsItemHovered()) {
		ImGui::SetTooltip("a.b.c or a.b.c.d, e.g. 1.2.0. It names the release in crash.log, in engine.log\nand in the properties of the .exe on Windows");
	}
	if (state.game_version_wrong) {
		ImGui::TextColored(colors().warning, "The version in project.snkproj is not a.b.c or a.b.c.d and is ignored.");
	}
}

void edt::project_settings_panel::draw_start_level()
{
	const project_settings::state& state = m_model.view();
	ImGui::SeparatorText("Start level");
	ImGui::PushID("start_level");
	if (state.start_level.empty()) {
		ImGui::TextUnformatted("No start level: a built game has nothing to open.");
	} else {
		ImGui::TextWrapped("%s", state.start_level.c_str());
	}
	if (state.start_level_missing) {
		ImGui::TextColored(colors().warning, "This level was not found.");
	}
	const picker::catalog* catalog = m_catalog ? m_catalog() : nullptr;
	ImGui::BeginDisabled(!catalog);
	if (ImGui::Button("Choose...")) {
		ImGui::OpenPopup(schema_ui::k_picker_popup);
	}
	ImGui::EndDisabled();
	const picker::filter levels{ desc::field_kind::desc_ref, "level_desc", {} };
	boost::json::value picked;
	if (catalog && schema_ui::draw_picker_popup(levels, *catalog, m_picker, k_start_level_field, picked)) {
		const std::string_view path = picked.is_object()
			? std::string_view(picked.as_object().at("path").as_string())
			: std::string_view(picked.as_string());
		m_message = m_model.set_start_level(std::string(path));
	}
	ImGui::PopID();
}

void edt::project_settings_panel::on_hidden()
{
	drop_dragged_bloom();
}

// The slider went while it was held: nothing was let go, so nothing is written.
void edt::project_settings_panel::drop_dragged_bloom()
{
	if (!m_dragged_bloom) return;
	m_dragged_bloom.reset();
	m_model.end_preview();
}

void edt::project_settings_panel::draw_lighting()
{
	using project_settings::lighting;
	const project_settings::state& state = m_model.view();
	const lighting shown = m_custom_wanted ? lighting::custom : state.choice;

	ImGui::SeparatorText("Lighting");
	ImGui::BeginDisabled(state.forced);
	if (ImGui::RadioButton("As before", shown == lighting::classic)) {
		m_custom_wanted = false;
		m_message = m_model.choose(lighting::classic);
	}
	if (state.linear_available && ImGui::RadioButton("Linear light", shown == lighting::linear)) {
		m_custom_wanted = false;
		m_message = m_model.choose(lighting::linear);
	}
	if (ImGui::RadioButton("Own pipeline", shown == lighting::custom)) {
		m_custom_wanted = state.choice != lighting::custom;
	}
	ImGui::EndDisabled();

	ImGui::Spacing();
	ImGui::PushTextWrapPos();
	if (shown != lighting::custom) {
		ImGui::TextUnformatted(shown == lighting::linear ? k_linear_note : k_classic_note);
	}
	ImGui::PopTextWrapPos();
	if (state.forced) {
		ImGui::TextColored(colors().warning, "Set by the launch parameter render/default_pipeline.");
	}
	if (shown == lighting::custom) {
		draw_custom_pipeline();
	}
	draw_bloom();

	ImGui::Spacing();
	ImGui::BeginDisabled(!m_model.can_revert());
	if (ImGui::Button("Revert")) {
		m_custom_wanted = false;
		m_message = m_model.revert();
	}
	ImGui::EndDisabled();
	if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
		ImGui::SetTooltip("Put back the lighting of when this window was opened");
	}
}

void edt::project_settings_panel::draw_bloom()
{
	const project_settings::state& state = m_model.view();
	if (state.choice == project_settings::lighting::classic) return drop_dragged_bloom();
	const project_settings::bloom_range takes = state.takes_bloom.value_or(project_settings::bloom_range{});
	float strength = m_dragged_bloom.value_or(state.bloom.value_or(takes.usual));

	ImGui::Spacing();
	ImGui::BeginDisabled(!state.takes_bloom || state.bloom_forced);
	if (ImGui::SliderFloat("Bloom", &strength, takes.min, takes.max, strength == 0.f ? "off" : "%.2f", ImGuiSliderFlags_AlwaysClamp)) {
		m_dragged_bloom = strength;
		m_model.preview_bloom(strength);
	}
	if (ImGui::IsItemDeactivated() && m_dragged_bloom) {
		m_message = m_model.set_bloom(*m_dragged_bloom);
		m_dragged_bloom.reset();
	}
	ImGui::EndDisabled();
	if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
		ImGui::SetTooltip("%s", state.bloom_forced ? "Set by the launch parameter render/bloom"
			: state.takes_bloom ? "A soft glow around what is brighter than white. 0 is off and costs nothing" : "This pipeline declares no bloom");
	}
}

void edt::project_settings_panel::draw_custom_pipeline()
{
	const project_settings::state& state = m_model.view();
	const bool has_path = state.choice == project_settings::lighting::custom;
	if (has_path) {
		ImGui::TextWrapped("The project draws with its own pipeline: %s.", state.pipeline.c_str());
	} else {
		ImGui::TextUnformatted("No pipeline chosen yet.");
	}
	if (has_path && state.missing) {
		ImGui::TextColored(colors().warning, "This pipeline was not found; the engine's pipeline draws.");
	}

	const picker::catalog* catalog = m_catalog ? m_catalog() : nullptr;
	ImGui::BeginDisabled(state.forced || !catalog);
	if (ImGui::Button("Choose...")) {
		ImGui::OpenPopup(schema_ui::k_picker_popup);
	}
	ImGui::EndDisabled();
	const picker::filter pipelines{ desc::field_kind::desc_ref, "pipeline_desc", {} };
	boost::json::value picked;
	if (catalog && schema_ui::draw_picker_popup(pipelines, *catalog, m_picker, k_pipeline_field, picked)) {
		const std::string_view path = picked.is_object()
			? std::string_view(picked.as_object().at("path").as_string())
			: std::string_view(picked.as_string());
		m_message = m_model.choose(project_settings::lighting::custom, path);
		if (m_message.empty()) m_custom_wanted = false;
	}
}
