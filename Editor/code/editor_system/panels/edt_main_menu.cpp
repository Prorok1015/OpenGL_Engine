#include "edt_main_menu.h"
#include "edt_ui_probe_imgui.h"
#include <snk/common/logger/engine_log.h>
#include <imgui.h>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <optional>
#include <string_view>

namespace {
	ImGuiKey key_from_name(std::string_view name)
	{
		if (name.size() == 1) {
			const char c = name[0];
			if (c >= 'A' && c <= 'Z') return static_cast<ImGuiKey>(ImGuiKey_A + (c - 'A'));
			if (c >= '0' && c <= '9') return static_cast<ImGuiKey>(ImGuiKey_0 + (c - '0'));
			switch (c) {
			case '`': return ImGuiKey_GraveAccent;
			case '[': return ImGuiKey_LeftBracket;
			case ']': return ImGuiKey_RightBracket;
			case '\\': return ImGuiKey_Backslash;
			case '\'': return ImGuiKey_Apostrophe;
			case ',': return ImGuiKey_Comma;
			case '-': return ImGuiKey_Minus;
			case '.': return ImGuiKey_Period;
			case '/': return ImGuiKey_Slash;
			case ';': return ImGuiKey_Semicolon;
			case '=': return ImGuiKey_Equal;
			default: return ImGuiKey_None;
			}
		}
		if (name.size() <= 3 && name[0] == 'F') {
			int number = 0;
			for (const char c : name.substr(1)) {
				if (c < '0' || c > '9') return ImGuiKey_None;
				number = number * 10 + (c - '0');
			}
			if (number >= 1 && number <= 12) return static_cast<ImGuiKey>(ImGuiKey_F1 + (number - 1));
			return ImGuiKey_None;
		}
		struct named { std::string_view name; ImGuiKey key; };
		static constexpr named NAMED[] = {
			{ "DELETE", ImGuiKey_Delete }, { "ESCAPE", ImGuiKey_Escape }, { "ENTER", ImGuiKey_Enter },
			{ "SPACE", ImGuiKey_Space }, { "TAB", ImGuiKey_Tab }, { "BACKSPACE", ImGuiKey_Backspace },
			{ "INSERT", ImGuiKey_Insert }, { "HOME", ImGuiKey_Home }, { "END", ImGuiKey_End },
			{ "PAGEUP", ImGuiKey_PageUp }, { "PAGEDOWN", ImGuiKey_PageDown },
			{ "UP", ImGuiKey_UpArrow }, { "DOWN", ImGuiKey_DownArrow },
			{ "LEFT", ImGuiKey_LeftArrow }, { "RIGHT", ImGuiKey_RightArrow },
		};
		for (const named& n : NAMED) {
			if (n.name == name) return n.key;
		}
		return ImGuiKey_None;
	}

	void draw_panel_toggles(edt::panel_registry& panels, edt::ui_probe* probe)
	{
		for (const edt::panel_info& panel : panels.panels()) {
			if (!panel.show_in_view_menu) continue;
			bool open = panel.open;
			if (ImGui::MenuItem(panel.title.c_str(), nullptr, &open))
				panels.set_open(panel.id, open);
			edt::probe_last_item(probe, "menu", panel.title);
		}
	}
}

std::vector<edt::registration> edt::register_builtin_menus(action_registry& actions)
{
	std::vector<registration> out;
	out.push_back(actions.add_menu("File"));
	out.push_back(actions.add_menu("Project"));
	out.push_back(actions.add_menu("Edit"));
	out.push_back(actions.add_menu(std::string(view_menu_name)));
	out.push_back(actions.add_menu("Build"));
	out.push_back(actions.add_menu("Play"));
	out.push_back(actions.add_menu("Help"));
	out.push_back(actions.add({ .id = "help.about", .label = "About", .menu_path = "Help", .execute = no_args([] {}), .expose_as_tool = false }));
	return out;
}

void edt::log_ignored_chord(std::string_view why)
{
	const ImGuiIO& io = ImGui::GetIO();
	const bool modified = io.KeyCtrl || io.KeyAlt;
	for (int code = ImGuiKey_NamedKey_BEGIN; code < ImGuiKey_GamepadStart; ++code) {
		const ImGuiKey key = static_cast<ImGuiKey>(code);
		const bool function_key = key >= ImGuiKey_F1 && key <= ImGuiKey_F12;
		const bool modifier = key >= ImGuiKey_LeftCtrl && key <= ImGuiKey_RightSuper;
		// In a text field a chord with Ctrl or Alt edits the text; a function key still means a command.
		const bool typed = io.WantTextInput && !function_key;
		if (modifier || typed || (!modified && !function_key) || !ImGui::IsKeyPressed(key, false)) continue;
		egLOG_INFO("editor/keys", "{}{}{}{}: {}{}", io.KeyCtrl ? "Ctrl+" : "", io.KeyShift ? "Shift+" : "", io.KeyAlt ? "Alt+" : "",
			ImGui::GetKeyName(key), why, io.WantTextInput ? " (a text field has the keyboard)" : "");
		return;
	}
}

bool edt::fire_shortcuts(action_registry& actions, const std::function<bool(std::string_view)>& allowed)
{
	const ImGuiIO& io = ImGui::GetIO();
	std::optional<shortcut> pressed;
	actions.for_each_shortcut([&](const shortcut& chord) {
		if (pressed || chord.ctrl != io.KeyCtrl || chord.shift != io.KeyShift || chord.alt != io.KeyAlt) return;
		const ImGuiKey key = key_from_name(chord.key);
		if (key != ImGuiKey_None && ImGui::IsKeyPressed(key, false)) pressed = chord;
	});
	return pressed && actions.dispatch(*pressed, io.WantTextInput, allowed);
}

void edt::draw_main_menu(action_registry& actions, panel_registry& panels, ui_probe* probe)
{
	const ui_probe::scoped_pass probe_pass(probe, {"menu"});
	for (const std::string& menu : actions.menus()) {
		const ImVec2 at = ImGui::GetCursorScreenPos();
		const ImVec2 bar_clip_min = ImGui::GetWindowDrawList()->GetClipRectMin();
		const ImVec2 bar_clip_max = ImGui::GetWindowDrawList()->GetClipRectMax();
		// A popup taller than the room under the bar is moved over it, under the cursor, and the release chooses an item.
		const float work_bottom = ImGui::GetMainViewport()->WorkPos.y + ImGui::GetMainViewport()->WorkSize.y;
		const float max_height = work_bottom - ImGui::GetStyle().DisplaySafeAreaPadding.y - bar_clip_max.y;
		ImGui::SetNextWindowSizeConstraints(ImVec2(0.f, 0.f), ImVec2(FLT_MAX, std::max(max_height, ImGui::GetFrameHeight())));
		const bool open = ImGui::BeginMenu(menu.c_str());
		if (!open) {
			probe_last_item(probe, "menu", menu);
			continue;
		}
		if (probe) {
			// The open menu's popup is now the last item: the header is where BeginMenu put it in the menu bar.
			const float x = at.x + std::floor(ImGui::GetStyle().ItemSpacing.x * 0.5f);
			const ImVec2 text = ImGui::CalcTextSize(menu.c_str());
			probe_rect_in(probe, "menu", menu, ImVec2(x, at.y), ImVec2(x + text.x, at.y + text.y),
				true, bar_clip_min, bar_clip_max);
		}

		for (const menu_item_info& item : actions.items(menu)) {
			if (item.separator_before) ImGui::Separator();
			const char* shortcut_text = item.shortcut_text.empty() ? nullptr : item.shortcut_text.c_str();
			if (ImGui::MenuItem(item.label.c_str(), shortcut_text, item.checked, item.enabled))
				actions.activate(item.id);
			probe_last_item(probe, "menu", item.label);
			if (!item.enabled && !item.disabled_tooltip.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
				ImGui::SetTooltip("%s", item.disabled_tooltip.c_str());
		}
		if (menu == view_menu_name) draw_panel_toggles(panels, probe);
		ImGui::EndMenu();
	}
}
