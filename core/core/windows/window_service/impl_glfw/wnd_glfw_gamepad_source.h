#pragma once
#include <snk/window/wnd_gamepad_source.h>

namespace wnd
{
	class glfw_window_system;

	// The first joystick GLFW knows a gamepad mapping for, asked anew every poll, so one plugged or pulled while the game
	// runs comes and goes. Nothing while no window of the engine has the focus.
	class glfw_gamepad_source final : public gamepad_source
	{
	public:
		explicit glfw_gamepad_source(const glfw_window_system& windows) : m_windows(windows) {}

		bool poll(core::inp::gamepad_state& out) override;

	private:
		const glfw_window_system& m_windows;
	};
}
