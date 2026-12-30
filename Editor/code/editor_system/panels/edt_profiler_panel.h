#pragma once
#include <snk/editor/edt_panel_base.h>
#include <snk/gui/gui_profiler_overlay.h>
#include <memory>

namespace edt
{
	class ui_probe;

	// View > Profiler (#2307): the zones of the last frame, a table or a tree. F7 writes them to the log, the window open or not.
	class profiler_panel final : public panel_base
	{
	public:
		explicit profiler_panel(std::shared_ptr<ui_probe> probe = {});

	protected:
		void on_before_begin() override;
		void on_render() override;
		void on_hidden() override;

	private:
		gui::profiler_overlay m_overlay;
		std::shared_ptr<ui_probe> m_ui_probe;
	};
}
