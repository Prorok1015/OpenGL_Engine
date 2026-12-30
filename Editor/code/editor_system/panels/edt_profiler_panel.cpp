#include "edt_profiler_panel.h"
#include "edt_ui_metrics.h"
#include "edt_ui_probe_imgui.h"
#include <imgui.h>
#include <utility>

edt::profiler_panel::profiler_panel(std::shared_ptr<ui_probe> probe)
	: panel_base("profiler", "Profiler")
	, m_ui_probe(std::move(probe))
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

	const ui_probe::scoped_pass pass(m_ui_probe.get(), { "profiler" });
	const ImVec2 min = ImGui::GetWindowPos();
	const ImVec2 size = ImGui::GetWindowSize();
	probe_rect(m_ui_probe.get(), "profiler", "window", min, ImVec2(min.x + size.x, min.y + size.y), true);
}

void edt::profiler_panel::on_hidden()
{
	m_overlay.check_hotkey();
}
