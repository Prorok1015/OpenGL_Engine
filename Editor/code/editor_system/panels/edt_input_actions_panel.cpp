#include "edt_input_actions_panel.h"
#include "edt_ui_metrics.h"
#include <snk/gui/gui_platform_backend.h>
#include <snk/gui/gui_theme.h>
#include <imgui.h>

namespace edt
{
	input_actions_panel::input_actions_panel()
		: panel_base("input_actions", "Input Actions")
	{
	}

	void input_actions_panel::rebuild_rows(const gs::input_actions& actions)
	{
		m_rows = input_actions_view::build_rows(*actions.project_map(), *actions.map(), actions.conflicts());
		m_rows_revision = actions.revision();
	}

	bool input_actions_panel::capturing() const
	{
		return m_capture.active() && ImGui::GetCurrentContext() != nullptr && ImGui::GetFrameCount() - m_rendered_frame <= 1;
	}

	bool input_actions_panel::update_capture(gs::input_actions& actions)
	{
		if (!m_capture.active()) return false;
		// The window is the only place a key is taken from: another window, or another application, ends the wait.
		if (ImGui::GetIO().AppFocusLost || !ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)) {
			m_capture.cancel();
			return false;
		}
		if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
			m_capture.cancel();
			return false;
		}

		std::optional<inp::action_binding> pad;
		if (m_input) {
			const inp::input_state now = m_input();
			pad = inp::pressed_pad_binding(m_input_before, now);
			m_input_before = now;
		}

		std::optional<inp::action_binding> picked;
		if (const auto key = gui::pressed_key()) {
			picked = *key;
		} else if (ImGui::IsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows) && !ImGui::IsAnyItemHovered()) {
			// A button of the panel acts on the release of its click: the press that lands on one (Reset all, "press...") is its own.
			if (const auto button = gui::clicked_mouse_button()) picked = *button;
		}
		if (!picked) picked = pad;
		if (!picked) return false;

		const std::string action = m_capture.action();
		const std::size_t slot = m_capture.slot();
		m_capture.cancel();
		m_message = input_actions_view::outcome_text(actions.rebind(action, slot, *picked, true), action, &*picked);
		return true;
	}

	void input_actions_panel::on_render()
	{
		gs::input_actions* actions = m_actions ? m_actions() : nullptr;
		if (!actions || !actions->map() || !actions->project_map()) {
			m_capture.cancel();
			ImGui::TextDisabled("The project has no input actions");
			return;
		}
		// Not drawn for a while (the game layout, a hidden tab): the wait is over, it must not come back with the panel.
		if (ImGui::GetFrameCount() - m_rendered_frame > 1) m_capture.cancel();
		m_rendered_frame = ImGui::GetFrameCount();
		// A key that ended the wait may also have pressed the focused button (navigation): that press is not a request.
		const bool took_input = update_capture(*actions);
		if (m_rows_revision != actions->revision()) rebuild_rows(*actions);

		// What a button asked for; done after the table, which reads rows a change replaces.
		struct request
		{
			enum class kind { none, assign, remove, reset, reset_all } what = kind::none;
			std::string action;
			std::size_t slot = 0;
		} asked;

		if (ImGui::Button("Reset all")) asked.what = request::kind::reset_all;
		ImGui::SameLine();
		if (m_capture.active()) {
			ImGui::TextUnformatted("Press a key, a mouse button or a gamepad input; Esc cancels");
		} else if (!m_message.empty()) {
			ImGui::TextUnformatted(m_message.c_str());
		} else {
			ImGui::TextDisabled("Click a binding to change it");
		}
		if (const auto why = input_actions_view::unsaved_text(actions->has_user_folder(), actions->user_file_saved()); !why.empty()) {
			ImGui::TextColored(colors().warning, "%.*s", static_cast<int>(why.size()), why.data());
		}
		ImGui::Separator();

		constexpr ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp;
		if (ImGui::BeginTable("##input_actions_rows", 3, flags)) {
			ImGui::TableSetupScrollFreeze(0, 1);
			ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthFixed, em(150.f));
			ImGui::TableSetupColumn("Bindings");
			ImGui::TableSetupColumn("##reset", ImGuiTableColumnFlags_WidthFixed, em(60.f));
			ImGui::TableHeadersRow();
			for (const input_actions_view::action_row& row : m_rows) {
				ImGui::PushID(row.name.c_str());
				ImGui::TableNextRow();
				ImGui::TableSetColumnIndex(0);
				ImGui::TextUnformatted(row.name.c_str());
				if (!row.shares_with.empty()) {
					ImGui::SameLine();
					ImGui::TextColored(colors().warning, "!");
					if (ImGui::IsItemHovered()) {
						std::string others;
						for (const std::string& other : row.shares_with) others += (others.empty() ? "" : ", ") + other;
						ImGui::SetTooltip("Shares a binding with: %s", others.c_str());
					}
				}
				ImGui::TableSetColumnIndex(1);
				for (std::size_t slot = 0; slot < row.bindings.size(); ++slot) {
					ImGui::PushID(static_cast<int>(slot));
					const bool waiting = m_capture.waits_on(row.name, slot);
					const std::string label = waiting ? std::string{ "press..." } : row.bindings[slot].text + (row.bindings[slot].changed ? " *" : "");
					if (waiting) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
					if (ImGui::Button(label.c_str())) asked = { request::kind::assign, row.name, slot };
					if (waiting) ImGui::PopStyleColor();
					ImGui::SameLine(0.f, em(2.f));
					if (ImGui::SmallButton("x")) asked = { request::kind::remove, row.name, slot };
					ImGui::SameLine();
					ImGui::PopID();
				}
				if (ImGui::SmallButton("+")) asked = { request::kind::assign, row.name, row.bindings.size() };
				ImGui::TableSetColumnIndex(2);
				ImGui::BeginDisabled(!row.changed);
				if (ImGui::Button("Reset")) asked = { request::kind::reset, row.name, 0 };
				ImGui::EndDisabled();
				ImGui::PopID();
			}
			ImGui::EndTable();
		}

		if (took_input) asked.what = request::kind::none;
		switch (asked.what) {
		case request::kind::none:
			break;
		case request::kind::assign:
			m_message.clear();
			m_capture.begin(asked.action, asked.slot);
			if (m_input) m_input_before = m_input();
			break;
		case request::kind::remove:
			m_capture.cancel();
			m_message = input_actions_view::outcome_text(actions->remove_binding(asked.action, asked.slot), asked.action, nullptr);
			break;
		case request::kind::reset:
			m_capture.cancel();
			m_message.clear();
			actions->reset_binding(asked.action);
			break;
		case request::kind::reset_all:
			m_capture.cancel();
			m_message.clear();
			actions->reset_all_bindings();
			break;
		}
	}
}
