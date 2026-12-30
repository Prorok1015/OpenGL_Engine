#include "edt_profiler_panel.h"
#include "edt_ui_metrics.h"
#include <imgui.h>

edt::profiler_panel::profiler_panel()
	: panel_base("profiler", "Profiler")
{
}

void edt::profiler_panel::on_before_begin()
{
	ImGui::SetNextWindowSize(ImVec2(em(620.f), em(500.f)), ImGuiCond_FirstUseEver);
}

void edt::profiler_panel::on_render()
{
	m_overlay.check_hotkey();
	m_overlay.draw();
}

void edt::profiler_panel::on_hidden()
{
	m_overlay.check_hotkey();
}
