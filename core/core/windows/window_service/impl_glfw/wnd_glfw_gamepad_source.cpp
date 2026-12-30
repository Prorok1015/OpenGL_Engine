#include "wnd_glfw_gamepad_source.h"
#include "wnd_glfw_window_system.h"
#include <GLFW/glfw3.h>

namespace
{
	static_assert(core::inp::gamepad_button_count == GLFW_GAMEPAD_BUTTON_LAST + 1, "the buttons are GLFW's, in its order");
	static_assert(core::inp::gamepad_axis_count == GLFW_GAMEPAD_AXIS_LAST + 1, "the axes are GLFW's, in its order");

	// GLFW reports a released trigger as -1.
	float from_released(float trigger) { return (trigger + 1.f) * 0.5f; }
}

bool wnd::glfw_gamepad_source::poll(core::inp::gamepad_state& out)
{
	out = {};
	if (!m_windows.has_focus()) return false;
	for (int joystick = GLFW_JOYSTICK_1; joystick <= GLFW_JOYSTICK_LAST; ++joystick) {
		GLFWgamepadstate state;
		if (!glfwJoystickIsGamepad(joystick) || !glfwGetGamepadState(joystick, &state)) continue;
		out.connected = true;
		for (std::size_t i = 0; i < out.buttons.size(); ++i) out.buttons[i] = state.buttons[i] == GLFW_PRESS;
		for (std::size_t i = 0; i < out.axes.size(); ++i) out.axes[i] = state.axes[i];
		for (const auto trigger : { core::inp::GAMEPAD_AXIS_IDS::LEFT_TRIGGER, core::inp::GAMEPAD_AXIS_IDS::RIGHT_TRIGGER }) {
			float& value = out.axes[static_cast<std::size_t>(trigger)];
			value = from_released(value);
		}
		return true;
	}
	return false;
}
