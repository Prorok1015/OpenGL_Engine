#pragma once
#include <imgui.h>
#include <optional>

namespace edt
{
	// What is drawn until begin() scrolls in the height that what follows leaves, so a window's buttons stay in view.
	// The footer's height is the one of the frame before: it may grow (an error line) with no size guessed.
	class window_footer
	{
	public:
		window_footer() : m_storage(ImGui::GetStateStorage()), m_key(ImGui::GetID("##window_footer"))
		{
			ImGui::BeginChild("##window_body", ImVec2(0.f, -m_storage->GetFloat(m_key, ImGui::GetFrameHeightWithSpacing())));
		}
		window_footer(const window_footer&) = delete;
		window_footer& operator=(const window_footer&) = delete;
		~window_footer()
		{
			if (m_top) {
				m_storage->SetFloat(m_key, ImGui::GetCursorPosY() - *m_top);
			} else {
				ImGui::EndChild();
			}
		}

		void begin()
		{
			ImGui::EndChild();
			m_top = ImGui::GetCursorPosY();
		}

	private:
		ImGuiStorage* m_storage;
		ImGuiID m_key;
		std::optional<float> m_top;
	};
}
