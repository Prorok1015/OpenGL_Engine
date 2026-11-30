#pragma once
#include <string>
#include <string_view>

namespace gui { struct theme_semantic_colors; }

namespace edt
{
	// The frame that shows where a search result went (#1511): one target at a time, fading out. The window that draws the
	// target calls draw_if_target right after the item; nothing else about the window changes.
	class reveal_highlight
	{
	public:
		static constexpr double k_duration = 1.2;

		void flash(std::string target, double now);
		bool is_target(std::string_view target) const { return !m_target.empty() && m_target == target; }
		// 1 right after flash, 0 once k_duration has passed.
		float strength(double now) const;
		// Frames the last item while the target flashes; false when it is not the target or the flash is over.
		bool draw_if_target(std::string_view target, const gui::theme_semantic_colors& colors);

	private:
		std::string m_target;
		double m_started = 0.0;
	};
}
