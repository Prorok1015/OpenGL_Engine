#include "edt_reveal_highlight.h"
#include "edt_ui_metrics.h"

#include <snk/gui/gui_theme.h>
#include <imgui.h>

#include <algorithm>

void edt::reveal_highlight::flash(std::string target, double now)
{
	m_target = std::move(target);
	m_started = now;
}

float edt::reveal_highlight::strength(double now) const
{
	if (m_target.empty()) return 0.f;
	const double left = 1.0 - (now - m_started) / k_duration;
	return static_cast<float>(std::clamp(left, 0.0, 1.0));
}

bool edt::reveal_highlight::draw_if_target(std::string_view target, const gui::theme_semantic_colors& colors)
{
	if (!is_target(target)) return false;
	const float fade = strength(ImGui::GetTime());
	if (fade <= 0.f) {
		m_target.clear();
		return false;
	}
	ImVec4 color = colors.info;
	color.w *= fade;
	const float grow = dpi_px(2.f);
	const ImVec2 from = ImGui::GetItemRectMin();
	const ImVec2 to = ImGui::GetItemRectMax();
	ImGui::GetWindowDrawList()->AddRect(ImVec2(from.x - grow, from.y - grow), ImVec2(to.x + grow, to.y + grow),
		ImGui::GetColorU32(color), ImGui::GetStyle().FrameRounding, 0, dpi_px(2.f));
	return true;
}
