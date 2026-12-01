#include "edt_game_settings_panel.h"
#include "edt_ui_metrics.h"
#include <snk/game/gs_game_settings_registry.h>
#include <snk/gui/gui_theme.h>
#include <imgui.h>
#include <cstdlib>
#include <cstring>
#include <limits>

namespace edt
{
	namespace
	{
		constexpr std::size_t k_text_capacity = 1024;

		double number_of(const std::string& text) { return std::strtod(text.c_str(), nullptr); }
		int int_of(const std::string& text) { return static_cast<int>(std::strtol(text.c_str(), nullptr, 10)); }
	}

	game_settings_panel::game_settings_panel()
		: panel_base("game_settings", "Game Settings")
	{
	}

	void game_settings_panel::show(const game_settings_view::edit_result& result)
	{
		m_message = result.message;
		m_message_is_problem = !result.applied || !result.message.empty();
	}

	void game_settings_panel::start_editing(const std::string& module, std::uint32_t id)
	{
		m_editing_module = module;
		m_editing = id;
	}

	void game_settings_panel::draw_row(const game_settings_view::section& part, const game_settings_view::row& row)
	{
		using namespace game_settings_view;
		ImGui::PushID(static_cast<int>(row.id));
		ImGui::TableNextRow();
		ImGui::TableSetColumnIndex(0);
		ImGui::TextUnformatted(row.label.c_str());
		if (ImGui::IsItemHovered()) {
			ImGui::BeginTooltip();
			ImGui::TextUnformatted(row.name.c_str());
			if (!row.description.empty()) ImGui::TextColored(colors().text_secondary, "%s", row.description.c_str());
			ImGui::EndTooltip();
		}

		ImGui::TableSetColumnIndex(1);
		ImGui::SetNextItemWidth(-std::numeric_limits<float>::min());
		const bool editing_this = m_editing == row.id && m_editing_module == part.module;
		ImGui::BeginDisabled(row.pinned_by_command_line);
		switch (row.kind) {
		case gs::setting_kind::boolean: {
			bool on = row.value == "true";
			if (ImGui::Checkbox("##value", &on)) show(m_model.set_bool(part.module, row.id, on));
			break;
		}
		case gs::setting_kind::integer: {
			int number = editing_this ? m_edit_int : int_of(row.value);
			bool changed = false;
			if (row.has_range()) {
				const int low = static_cast<int>(row.min);
				const int high = static_cast<int>(row.max);
				changed = ImGui::SliderInt("##value", &number, low, high);
			} else {
				changed = ImGui::InputInt("##value", &number);
			}
			if (changed) {
				start_editing(part.module, row.id);
				m_edit_int = number;
			}
			if (ImGui::IsItemDeactivated()) {
				if (ImGui::IsItemDeactivatedAfterEdit() && std::to_string(number) != row.value) show(m_model.set_int(part.module, row.id, number));
				m_editing = 0;
			}
			break;
		}
		case gs::setting_kind::real: {
			double number = editing_this ? m_edit_number : number_of(row.value);
			bool changed = false;
			if (row.has_range()) {
				changed = ImGui::SliderScalar("##value", ImGuiDataType_Double, &number, &row.min, &row.max, "%.3f");
			} else {
				changed = ImGui::InputDouble("##value", &number, row.step, row.step * 10.0, "%.4g");
			}
			if (changed) {
				start_editing(part.module, row.id);
				m_edit_number = number;
			}
			if (ImGui::IsItemDeactivated()) {
				if (ImGui::IsItemDeactivatedAfterEdit() && number != number_of(row.value)) show(m_model.set_real(part.module, row.id, number));
				m_editing = 0;
			}
			break;
		}
		case gs::setting_kind::text: {
			if (!row.options.empty()) {
				if (ImGui::BeginCombo("##value", row.value.c_str())) {
					for (const std::string& option : row.options) {
						if (ImGui::Selectable(option.c_str(), option == row.value) && option != row.value) show(m_model.set_text(part.module, row.id, option));
					}
					ImGui::EndCombo();
				}
			} else {
				char buffer[k_text_capacity] = {};
				const std::string& shown = editing_this ? m_edit_text : row.value;
				std::strncpy(buffer, shown.c_str(), sizeof(buffer) - 1);
				if (ImGui::InputText("##value", buffer, sizeof(buffer))) {
					start_editing(part.module, row.id);
					m_edit_text = buffer;
				}
				if (ImGui::IsItemDeactivated()) {
					if (ImGui::IsItemDeactivatedAfterEdit() && row.value != buffer) show(m_model.set_text(part.module, row.id, buffer));
					m_editing = 0;
				}
			}
			break;
		}
		}
		ImGui::EndDisabled();
		if (row.pinned_by_command_line && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Held by --set: the command line decides");

		ImGui::TableSetColumnIndex(2);
		const ImVec4 tone = row.source == gs::setting_source::default_value ? colors().text_secondary
			: row.source == gs::setting_source::project ? colors().info
			: row.source == gs::setting_source::user ? colors().success
			: colors().warning;
		const std::string_view source = source_text(row.source);
		ImGui::TextColored(tone, "%.*s", static_cast<int>(source.size()), source.data());
		ImGui::SameLine();
		ImGui::BeginDisabled(!row.resettable());
		if (ImGui::SmallButton("Reset")) show(m_model.reset(part.module, row.id));
		ImGui::EndDisabled();
		ImGui::PopID();
	}

	void game_settings_panel::draw_section(const game_settings_view::section& part)
	{
		using namespace game_settings_view;
		for (const group& category : part.groups) {
			if (!ImGui::CollapsingHeader(category.category.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) continue;
			ImGui::PushID(category.category.c_str());
			constexpr ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp;
			if (ImGui::BeginTable("##settings", 3, flags)) {
				ImGui::TableSetupColumn("Setting", ImGuiTableColumnFlags_WidthFixed, em(160.f));
				ImGui::TableSetupColumn("Value");
				ImGui::TableSetupColumn("Source", ImGuiTableColumnFlags_WidthFixed, em(110.f));
				for (const std::size_t index : category.rows) draw_row(part, part.rows[index]);
				ImGui::EndTable();
			}
			ImGui::PopID();
		}
	}

	void game_settings_panel::on_render()
	{
		using namespace game_settings_view;
		if (m_model.refresh(m_registry ? m_registry() : nullptr, !m_user_file || m_user_file()) && m_editing != 0 &&
			!m_model.has_row(m_editing_module, m_editing)) {
			m_editing = 0;
		}
		if (m_model.sections().empty()) {
			ImGui::TextDisabled("No game module is loaded");
			return;
		}
		if (m_model.empty()) {
			ImGui::TextDisabled("The loaded modules declare no settings");
			return;
		}

		m_model.set_filter(m_filter);
		ImGui::SetNextItemWidth(em(180.f));
		ImGui::InputTextWithHint("##filter", "Filter", m_filter, sizeof(m_filter));
		ImGui::SameLine();
		if (ImGui::Button("Reset all")) show(m_model.reset_all());
		if (!m_model.user_file()) ImGui::TextColored(colors().text_secondary, "Not saved: there is no player's file");
		if (!m_message.empty()) ImGui::TextColored(m_message_is_problem ? colors().warning : colors().text_secondary, "%s", m_message.c_str());
		ImGui::Separator();

		const bool several = m_model.sections().size() > 1;
		bool any = false;
		for (const section& part : m_model.sections()) {
			if (part.groups.empty()) continue;
			any = true;
			if (several) {
				if (!ImGui::CollapsingHeader(part.module.c_str(), ImGuiTreeNodeFlags_DefaultOpen)) continue;
				ImGui::PushID(part.module.c_str());
				ImGui::Indent();
				draw_section(part);
				ImGui::Unindent();
				ImGui::PopID();
			} else {
				draw_section(part);
			}
		}
		if (!any) ImGui::TextDisabled("No setting matches the filter");
	}
}
