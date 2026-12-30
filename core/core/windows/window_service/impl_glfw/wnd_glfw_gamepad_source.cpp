#include "wnd_glfw_gamepad_source.h"
#include "wnd_glfw_window_system.h"
#include <GLFW/glfw3.h>
#include <snk/common/logger/engine_log.h>

namespace
{
	static_assert(core::inp::gamepad_button_count == GLFW_GAMEPAD_BUTTON_LAST + 1, "the buttons are GLFW's, in its order");
	static_assert(core::inp::gamepad_axis_count == GLFW_GAMEPAD_AXIS_LAST + 1, "the axes are GLFW's, in its order");
}

void wnd::glfw_gamepad_source::warn_of_unknown(int joystick)
{
	if (!glfwJoystickPresent(joystick)) {
		m_warned.reset(static_cast<std::size_t>(joystick));
		return;
	}
	if (m_warned.test(static_cast<std::size_t>(joystick))) return;
	m_warned.set(static_cast<std::size_t>(joystick));
	const char* name = glfwGetJoystickName(joystick);
	egLOG_WARN("input", "'{}' is not read: GLFW knows no gamepad mapping for it", name ? name : "?");
}

bool wnd::glfw_gamepad_source::poll(core::inp::gamepad_state& out)
{
	out = {};
	if (!m_windows.has_focus()) return false;
	for (int joystick = GLFW_JOYSTICK_1; joystick <= GLFW_JOYSTICK_LAST; ++joystick) {
		GLFWgamepadstate state;
		if (!glfwJoystickIsGamepad(joystick)) {
			warn_of_unknown(joystick);
			continue;
		}
		if (!glfwGetGamepadState(joystick, &state)) continue;
		out.connected = true;
		for (std::size_t i = 0; i < core::inp::gamepad_button_count; ++i) out.buttons[i] = state.buttons[i] == GLFW_PRESS;
		for (std::size_t i = 0; i < core::inp::gamepad_axis_count; ++i) out.axes[i] = state.axes[i];
		for (const auto trigger : { core::inp::GAMEPAD_AXIS_IDS::LEFT_TRIGGER, core::inp::GAMEPAD_AXIS_IDS::RIGHT_TRIGGER }) {
			float& value = out.axes[static_cast<std::size_t>(trigger)];
			value = core::inp::trigger_from_glfw(value);
		}
		return true;
	}
	return false;
}
