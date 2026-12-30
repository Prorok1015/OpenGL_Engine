#pragma once
#include <snk/window/wnd_window_system.h>

namespace wnd
{
	// The canvas of a browser page as the one window (#2281), without input yet.
	class web_window_system final : public window_system
	{
	public:
		web_window_system();

		void init() override {}
		std::shared_ptr<window> get_active_window() override { return m_window; }
		float get_active_content_scale() const override { return m_window->get_content_scale(); }
		bool is_stop_running() override { return m_window->is_shutdown(); }
		void pool_events() const override {}
		void init_windows_frame_time() const override {}
		void process_windows() const override {}

	private:
		std::shared_ptr<window> m_window;
	};
}
