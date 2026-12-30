#pragma once
#include <snk/editor/edt_panel_base.h>
#include <snk/gui/gui_profiler_overlay.h>

namespace edt
{
	// View > Profiler (#2307): the zones of the last frame, a table or a tree. F7 writes them to the log, the window open or not.
	class profiler_panel final : public panel_base
	{
	public:
		profiler_panel();

	protected:
		void on_before_begin() override;
		void on_render() override;
		void on_hidden() override;

	private:
		gui::profiler_overlay m_overlay;
	};
}
