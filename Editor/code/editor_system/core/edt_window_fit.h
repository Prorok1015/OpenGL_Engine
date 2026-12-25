#pragma once
#include <imgui.h>
#include <algorithm>
#include <cfloat>

namespace edt
{
	// The size limits of the next window: no taller than the screen, no smaller than `min_size` unless the screen is.
	// One call, as ImGui keeps only the last limits set: a panel that needs a minimum calls it in on_before_begin().
	inline void fit_next_window_to_screen(const ImVec2& min_size = ImVec2(0.f, 0.f))
	{
		const ImVec2 screen = ImGui::GetMainViewport()->WorkSize;
		ImGui::SetNextWindowSizeConstraints(ImVec2(std::min(min_size.x, screen.x), std::min(min_size.y, screen.y)),
			ImVec2(FLT_MAX, screen.y));
	}
}
