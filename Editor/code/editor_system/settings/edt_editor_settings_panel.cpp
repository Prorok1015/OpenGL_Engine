#include "edt_editor_settings_panel.h"
#include "edt_window_footer.h"
#include "edt_theme_settings.h"
#include "edt_ui_fonts.h"
#include "edt_ui_metrics.h"
#include "../search/edt_reveal_highlight.h"

#include <imgui.h>

#include <algorithm>
#include <format>
#include <string>

namespace
{
	std::string label_of(const res::tag& preset)
	{
		const std::string name = edt::theme_name_of(preset);
		return edt::is_personal_theme(preset) ? name : name + " (built-in)";
	}

	std::string font_label_of(const res::tag& font)
	{
		return font.view().starts_with(edt::k_personal_fonts) ? edt::theme_name_of(font) + " (edt://fonts/)"
			: std::string{ "Noto Sans (UI font)" };
	}
}

edt::editor_settings_panel::editor_settings_panel(theme_settings_model& model)
	: panel_base(k_id, k_title)
	, m_model(model)
{
}

void edt::editor_settings_panel::on_before_begin()
{
	ImGui::SetNextWindowSize(ImVec2(em(520.f), em(640.f)), ImGuiCond_FirstUseEver);
	if (m_focus) {
		ImGui::SetNextWindowFocus();
		m_focus = false;
	}
}

// A field drawn here is also listed in editor_settings_search_entries (below, same labels): add it there too.
void edt::editor_settings_panel::on_render()
{
	window_footer footer;
	if (!m_model.available()) {
		ImGui::TextDisabled("There is no renderer (headless): the theme cannot be changed.");
	} else {
		bold_separator_text("Theme");
		draw_theme_list();
		bold_separator_text("Preset");
		draw_preset_editor();
		if (!m_model.last_message().empty()) {
			ImGui::Spacing();
			ImGui::TextWrapped("%s", m_model.last_message().c_str());
		}
	}
	draw_autosave();
	draw_timeline();
	draw_modeller();
	m_scroll_to_target = false;
	m_open_sections = false;
	footer.begin();
	draw_save_bar();
}

void edt::editor_settings_panel::draw_save_bar()
{
	if (!m_model.available() || !m_model.working() || !m_model.editable()) return;
	ImGui::Separator();
	ImGui::BeginDisabled(!m_model.dirty());
	if (ImGui::Button("Save")) {
		m_model.save();
	}
	ImGui::SameLine();
	if (ImGui::Button("Revert")) {
		m_model.revert();
	}
	ImGui::EndDisabled();
}

void edt::editor_settings_panel::reveal_field(const std::string& label)
{
	m_target = label;
	m_scroll_to_target = true;
	m_open_sections = true;
	if (m_highlight) m_highlight->flash(label, ImGui::GetTime());
}

void edt::editor_settings_panel::mark(std::string_view label)
{
	if (m_target.empty() || m_target != label) return;
	if (m_scroll_to_target) {
		ImGui::SetScrollHereY();
		m_scroll_to_target = false;
	}
	if (m_highlight && !m_highlight->draw_if_target(label, colors())) m_target.clear();
}

void edt::editor_settings_panel::open_if_revealed()
{
	if (m_open_sections) ImGui::SetNextItemOpen(true, ImGuiCond_Always);
}

void edt::editor_settings_panel::draw_autosave()
{
	if (!m_autosave.get || !m_autosave.set) {
		return;
	}
	bold_separator_text("Autosave");
	autosave_settings current = m_autosave.get();
	bool enabled = current.enabled;
	if (ImGui::Checkbox("Autosave unsaved documents", &enabled)) {
		current.enabled = enabled;
		m_autosave_message = m_autosave.set(current);
	}
	mark("Autosave unsaved documents");
	if (!m_interval_active) {
		m_interval_edit = current.interval_seconds;
	}
	ImGui::SetNextItemWidth(em(120.f));
	ImGui::InputInt("Interval (seconds)", &m_interval_edit, 0, 0);
	m_interval_active = ImGui::IsItemActive();
	mark("Interval (seconds)");
	if (ImGui::IsItemDeactivatedAfterEdit()) {
		current.interval_seconds = std::clamp(m_interval_edit, k_autosave_min_interval, k_autosave_max_interval);
		m_interval_edit = current.interval_seconds;
		m_autosave_message = m_autosave.set(current);
	}
	ImGui::TextDisabled("Written %d s after the first unsaved edit into the project's cache://autosave/; the source files are not touched.",
		current.interval_seconds);
	if (m_autosave.blocked) {
		if (const std::string blocked = m_autosave.blocked(); !blocked.empty()) {
			ImGui::TextDisabled("%s", blocked.c_str());
		}
	}
	if (!m_autosave_message.empty()) {
		ImGui::TextWrapped("%s", m_autosave_message.c_str());
	}
}

void edt::editor_settings_panel::draw_modeller()
{
	if (!m_modeller.get || !m_modeller.set) {
		return;
	}
	bold_separator_text("Modeller");
	modeller_settings current = m_modeller.get();
	bool changed = false;
	const auto step_field = [&](const char* label, const char* mark_label, float& value, float low, float high, const char* format) {
		ImGui::SetNextItemWidth(em(120.f));
		float edited = value;
		ImGui::InputFloat(label, &edited, 0.f, 0.f, format);
		mark(mark_label);
		if (ImGui::IsItemDeactivatedAfterEdit()) {
			value = std::clamp(edited, low, high);
			changed = true;
		}
	};
	step_field("Move step##modeller", "Move step", current.move_step, k_modeller_min_step, k_modeller_max_step, "%.4f");
	step_field("Rotate step (degrees)##modeller", "Rotate step (degrees)", current.rotate_step_degrees, k_modeller_min_step, k_modeller_max_rotate_step, "%.2f");
	step_field("Scale step##modeller", "Scale step", current.scale_step, k_modeller_min_step, k_modeller_max_step, "%.4f");
	ImGui::TextDisabled("Hold Ctrl while dragging the gizmo in the mesh modeller to snap to these steps.");
	if (changed) {
		m_modeller_message = m_modeller.set(current);
	}
	if (!m_modeller_message.empty()) {
		ImGui::TextWrapped("%s", m_modeller_message.c_str());
	}
}

void edt::editor_settings_panel::draw_timeline()
{
	if (!m_timeline.get || !m_timeline.set_snap) {
		return;
	}
	bold_separator_text("Timeline");
	const float snap = m_timeline.get().snap;
	ImGui::SetNextItemWidth(em(120.f));
	if (ImGui::BeginCombo("Snap step##timeline", timeline_snap_label(snap))) {
		for (const timeline_snap_choice& choice : k_timeline_snaps) {
			if (ImGui::Selectable(choice.label, choice.step == snap)) m_timeline_message = m_timeline.set_snap(choice.step);
		}
		ImGui::EndCombo();
	}
	mark("Snap step");
	if (!m_timeline_message.empty()) {
		ImGui::TextWrapped("%s", m_timeline_message.c_str());
	}
}

void edt::editor_settings_panel::draw_theme_list()
{
	const res::tag current = m_model.current();
	if (ImGui::BeginCombo("##theme", label_of(current).c_str())) {
		for (const res::tag& preset : m_model.presets()) {
			const bool selected = preset == current;
			if (ImGui::Selectable(label_of(preset).c_str(), selected) && !selected) {
				m_model.choose(preset);
			}
		}
		ImGui::EndCombo();
	}
	mark("Theme");
	ImGui::SameLine();
	if (ImGui::Button("Refresh")) {
		m_model.refresh();
	}
	ImGui::TextDisabled("Your presets: %s   Your fonts (.ttf, .otf): %s", k_personal_themes.data(),
		k_personal_fonts.data());
}

void edt::editor_settings_panel::draw_preset_editor()
{
	gui::theme_desc* preset = m_model.working();
	if (!preset) {
		ImGui::TextDisabled("Loading %s...", m_model.working_tag().view().data());
		return;
	}
	if (!m_model.editable()) {
		ImGui::TextWrapped("A built-in preset cannot be changed. Duplicate it to edit your own copy.");
		draw_duplicate();
		return;
	}

	bool changed = false;
	bool classic = preset->base == gui::theme_base::imgui_dark;
	if (ImGui::Checkbox("ImGui's own dark colors and sizes", &classic)) {
		preset->base = classic ? gui::theme_base::imgui_dark : gui::theme_base::palette;
		changed = true;
	}
	mark("ImGui's own dark colors and sizes");
	if (!classic) {
		changed |= ImGui::Checkbox("Light (dark text on light panels)", &preset->light);
		mark("Light");
		open_if_revealed();
		const bool colors_open = ImGui::TreeNodeEx("Colors", ImGuiTreeNodeFlags_DefaultOpen);
		mark("Colors");
		if (colors_open) {
			const std::pair<const char*, glm::vec3*> colors[] = {
				{ "Window", &preset->window }, { "Panel", &preset->panel }, { "Frame", &preset->frame },
				{ "Frame hover", &preset->frame_hover }, { "Border", &preset->border }, { "Text", &preset->text },
				{ "Text dim", &preset->text_dim }, { "Accent", &preset->accent },
				{ "Accent hover", &preset->accent_hover }, { "Selection", &preset->selection },
			};
			for (const auto& [name, color] : colors) {
				changed |= ImGui::ColorEdit3(name, &color->x, ImGuiColorEditFlags_DisplayHex);
			}
			ImGui::TreePop();
		}
		open_if_revealed();
		if (ImGui::TreeNodeEx("Sizes", ImGuiTreeNodeFlags_DefaultOpen)) {
			changed |= ImGui::SliderFloat("Rounding", &preset->rounding, 0.f, 16.f, "%.0f");
			mark("Rounding");
			changed |= ImGui::SliderFloat("Scrollbar rounding", &preset->scrollbar_rounding, 0.f, 16.f, "%.0f");
			mark("Scrollbar rounding");
			changed |= ImGui::SliderFloat2("Window padding", &preset->window_padding.x, 0.f, 32.f, "%.0f");
			mark("Window padding");
			changed |= ImGui::SliderFloat2("Frame padding", &preset->frame_padding.x, 0.f, 32.f, "%.0f");
			mark("Frame padding");
			changed |= ImGui::SliderFloat2("Item spacing", &preset->item_spacing.x, 0.f, 32.f, "%.0f");
			mark("Item spacing");
			changed |= ImGui::SliderFloat("Scrollbar size", &preset->scrollbar_size, 4.f, 32.f, "%.0f");
			mark("Scrollbar size");
			changed |= ImGui::SliderFloat("Border size", &preset->border_size, 0.f, 4.f, "%.0f");
			mark("Border size");
			changed |= ImGui::SliderFloat("Tab line", &preset->tab_overline, 0.f, 8.f, "%.0f");
			mark("Tab line");
			ImGui::TreePop();
		}
	}
	open_if_revealed();
	const bool font_open = ImGui::TreeNodeEx("Font", ImGuiTreeNodeFlags_DefaultOpen);
	mark("Font");
	if (font_open) {
		if (ImGui::BeginCombo("Font", font_label_of(preset->font).c_str())) {
			for (const res::tag& font : m_model.fonts()) {
				if (ImGui::Selectable(font_label_of(font).c_str(), font == preset->font)) {
					preset->font = font;
					changed = true;
				}
			}
			ImGui::EndCombo();
		}
		// The atlas is rebuilt for a new size: the change is applied when the slider is let go.
		ImGui::SliderFloat("Size", &preset->font_size, 8.f, 48.f, "%.0f px");
		changed |= ImGui::IsItemDeactivatedAfterEdit();
		mark("Font size");
		changed |= ImGui::Checkbox("Icons", &preset->icons);
		mark("Icons");
		ImGui::TreePop();
	}
	if (changed) {
		m_model.edited();
	}

	draw_duplicate();
}

void edt::editor_settings_panel::draw_duplicate()
{
	ImGui::Spacing();
	ImGui::SetNextItemWidth(em(220.f));
	ImGui::InputTextWithHint("##new_name", "name of the copy", m_new_name.data(), m_new_name.size());
	mark("Duplicate preset");
	ImGui::SameLine();
	if (ImGui::Button("Duplicate") && !m_model.duplicate(m_new_name.data())) {
		m_new_name.fill('\0');
	}
}

// The labels are the ones the window draws (on_render and the draw_* functions above): keep both in step.
std::vector<edt::settings_search_entry> edt::editor_settings_search_entries(std::function<bool(const std::string& label)> reveal)
{
	const auto field = [&reveal](std::string section, std::string label, std::vector<std::string> keywords) {
		settings_search_entry entry;
		entry.window = editor_settings_panel::k_title;
		entry.section = std::move(section);
		entry.label = std::move(label);
		entry.keywords = std::move(keywords);
		entry.reveal = [reveal, label = entry.label] { return reveal(label); };
		return entry;
	};
	return {
		field("Theme", "Theme", { "preset", "тема", "оформление" }),
		field("Preset", "ImGui's own dark colors and sizes", { "classic", "классическая тема" }),
		field("Preset", "Light", { "dark text on light panels", "светлая тема" }),
		field("Preset", "Colors", { "colours", "цвета" }),
		field("Preset", "Rounding", { "скругление" }),
		field("Preset", "Scrollbar rounding", { "скругление полосы прокрутки" }),
		field("Preset", "Window padding", { "отступ окна" }),
		field("Preset", "Frame padding", { "отступ рамки" }),
		field("Preset", "Item spacing", { "расстояние между элементами" }),
		field("Preset", "Scrollbar size", { "размер полосы прокрутки" }),
		field("Preset", "Border size", { "рамка", "граница" }),
		field("Preset", "Tab line", { "линия вкладки" }),
		field("Preset", "Font", { "шрифт" }),
		field("Preset", "Font size", { "размер шрифта" }),
		field("Preset", "Icons", { "иконки", "значки" }),
		field("Preset", "Duplicate preset", { "copy", "копия", "дублировать" }),
		field("Autosave", "Autosave unsaved documents", { "автосохранение", "recovery" }),
		field("Autosave", "Interval (seconds)", { "интервал автосохранения" }),
		field("Timeline", "Snap step", { "timeline", "keys", "таймлайн", "прилипание" }),
		field("Modeller", "Move step", { "snap", "привязка", "шаг перемещения" }),
		field("Modeller", "Rotate step (degrees)", { "шаг поворота" }),
		field("Modeller", "Scale step", { "шаг масштаба" }),
	};
}
