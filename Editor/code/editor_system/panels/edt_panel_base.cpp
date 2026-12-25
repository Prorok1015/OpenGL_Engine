#include <snk/editor/edt_panel_base.h>
#include <snk/gui/gui_theme.h>
#include <imgui.h>
#include <algorithm>
#include <cfloat>

namespace edt
{
	panel_base::panel_base(std::string_view id, std::string_view title)
		: m_id(id), m_title(title)
	{
	}

	void panel_base::set_colors(const gui::theme_semantic_colors* colors)
	{
		m_colors = colors;
	}

	const gui::theme_semantic_colors& panel_base::colors() const
	{
		static const gui::theme_semantic_colors defaults;
		return m_colors ? *m_colors : defaults;
	}

	void panel_base::render()
	{
		if (!m_open) {
			on_hidden();
			return;
		}
		on_before_begin();
		// A window taller than the screen has its bottom, and the buttons there, out of reach.
		const ImGuiViewport* screen = ImGui::GetMainViewport();
		ImGui::SetNextWindowSizeConstraints(ImVec2(0.f, 0.f), ImVec2(FLT_MAX, screen->WorkSize.y));
		const bool shown = ImGui::Begin(m_title.c_str(), &m_open, m_flags);
		if (ImGui::IsWindowAppearing() && !ImGui::IsWindowDocked()) {
			const float lowest_top = screen->WorkPos.y + screen->WorkSize.y - ImGui::GetWindowHeight();
			const ImVec2 pos = ImGui::GetWindowPos();
			if (pos.y > lowest_top) ImGui::SetWindowPos(ImVec2(pos.x, std::max(screen->WorkPos.y, lowest_top)));
		}
		if (shown)
			on_render();
		else
			on_hidden();
		ImGui::End();
	}
}
