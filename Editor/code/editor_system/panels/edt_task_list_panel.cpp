#include "edt_task_list_panel.h"
#include "edt_ui_metrics.h"
#include <snk/gui/gui_theme.h>
#include <imgui.h>
#include <cfloat>
#include <cstdint>
#include <optional>
#include <utility>

namespace
{
	const char* state_name(edt::task_list_model::state status)
	{
		using state = edt::task_list_model::state;
		switch (status) {
		case state::waiting: return "waiting";
		case state::cancelling: return "cancelling";
		case state::cancelled: return "cancelled";
		case state::running: break;
		}
		return "running";
	}
}

edt::task_list_panel::task_list_panel(task_list_model::ports from)
	: panel_base("tasks", "Tasks"), m_model(std::move(from))
{
}

void edt::task_list_panel::on_render()
{
	m_model.refresh(ImGui::GetTime());
	if (!m_model.error().empty()) {
		ImGui::TextColored(colors().error, "%s", m_model.error().c_str());
		return;
	}
	if (!m_model.refusal().empty()) {
		ImGui::TextColored(colors().warning, "%s", m_model.refusal().c_str());
	}
	if (m_model.rows().empty()) {
		ImGui::TextDisabled("Nothing runs in the background");
		return;
	}
	std::optional<std::uint64_t> to_cancel;
	constexpr ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchProp;
	if (ImGui::BeginTable("##tasks", 5, flags)) {
		ImGui::TableSetupColumn("Task");
		ImGui::TableSetupColumn("State", ImGuiTableColumnFlags_WidthFixed, edt::em(90.f));
		ImGui::TableSetupColumn("Progress", ImGuiTableColumnFlags_WidthFixed, edt::em(120.f));
		ImGui::TableSetupColumn("Now");
		ImGui::TableSetupColumn("##cancel", ImGuiTableColumnFlags_WidthFixed, edt::em(70.f));
		ImGui::TableHeadersRow();
		for (const task_list_model::row& row : m_model.rows()) {
			ImGui::PushID(static_cast<int>(row.id));
			ImGui::TableNextRow();
			ImGui::TableSetColumnIndex(0);
			ImGui::TextUnformatted(row.name.c_str());
			ImGui::TableSetColumnIndex(1);
			ImGui::TextUnformatted(state_name(row.status));
			ImGui::TableSetColumnIndex(2);
			ImGui::ProgressBar(row.fraction, ImVec2(-FLT_MIN, 0));
			ImGui::TableSetColumnIndex(3);
			ImGui::TextUnformatted(row.note.c_str());
			ImGui::TableSetColumnIndex(4);
			if (row.cancellable && ImGui::SmallButton("Cancel")) to_cancel = row.id;
			ImGui::PopID();
		}
		ImGui::EndTable();
	}
	if (to_cancel) m_model.cancel(*to_cancel);
}
