#pragma once
#include <cstdint>

#include <glm/glm.hpp>

#include <snk/core_input/inp_input_event.hpp>

namespace core::inp
{
	enum class KEY_ACTION : uint8_t
	{
		NONE,
		UP,
		DOWN,
	};

	// Physical key positions named after the US layout (GLFW key tokens), not the characters they type: right for
	// shortcuts on any layout. Text goes through char_event. Values index arrays and are appended-only (new keys before COUNT).
	enum class KEYBOARD_BUTTONS : uint8_t
	{
		A, B, C, D, E, F, G, H, I, J, K, L, M, N, O, P, Q, R, S, T, U, V, W, X, Y, Z,
		SPACE, APOSTROPHE, COMMA, MINUS, PERIOD, SLASH,
		K_0, K_1, K_2, K_3, K_4, K_5, K_6, K_7, K_8, K_9,
		SEMICOLON, EQUAL,
		ESCAPE, ENTER, TAB, BACKSPACE, INSERT, DELETE,
		RIGHT, LEFT, DOWN, UP, PAGE_UP, PAGE_DOWN, HOME, END,
		CAPS_LOCK, SCROLL_LOCK, NUM_LOCK, PRINT_SCREEN, PAUSE,
		F1, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12, F13, F14, F15, F16, F17, F18, F19, F20, F21, F22, F23, F24, F25,
		KP_0, KP_1, KP_2, KP_3, KP_4, KP_5, KP_6, KP_7, KP_8, KP_9, KP_DECIMAL, KP_DIVIDE, KP_MULTIPLY, KP_SUBTRACT, KP_ADD, KP_ENTER, KP_EQUAL,
		LEFT_SHIFT, LEFT_CONTROL, LEFT_ALT, LEFT_SUPER, RIGHT_SHIFT, RIGHT_CONTROL, RIGHT_ALT, RIGHT_SUPER, MENU,
		GRAVE_ACCENT, LEFT_BRACKET, BACKSLASH, RIGHT_BRACKET, WORLD_1, WORLD_2, COUNT
	};

	// Append-only: values index key-state arrays, so keys added after MENU must not shift it.
	static_assert(static_cast<int>(KEYBOARD_BUTTONS::MENU) == 113 && KEYBOARD_BUTTONS::GRAVE_ACCENT > KEYBOARD_BUTTONS::MENU
		&& KEYBOARD_BUTTONS::WORLD_2 < KEYBOARD_BUTTONS::COUNT);

	enum class MOUSE_BUTTONS : uint8_t
	{
		LEFT,
		RIGHT,
		MIDDLE,

		BTN_1 = LEFT,
		BTN_2 = RIGHT,
		BTN_3 = MIDDLE,
		BTN_4,
		BTN_5,
		BTN_6,
		BTN_7,
		BTN_8,
		LAST,
		COUNT
	};

	struct keyboard_event { KEYBOARD_BUTTONS key; KEY_ACTION action; };
	// A held key repeats, at the platform's rate; it is no new press.
	struct key_repeat_event { KEYBOARD_BUTTONS key; };
	struct mouse_click_event { MOUSE_BUTTONS key; KEY_ACTION action; };
	struct cursor_move_event { glm::vec2 pos;};
	struct scroll_move_event { glm::vec2 direction; };
	// The cursor crossed the window's client area border; no cursor_move_event follows a leave.
	struct cursor_entered_event { bool entered; };
	// Text input: one Unicode code point (UTF-32), already layout/IME/modifier-resolved by the platform.
	struct char_event { char32_t codepoint; };
	// Drawable size in pixels (not window units); cursor_move_event.pos is in the same space.
	struct framebuffer_resized { glm::ivec2 size; };
	struct content_scale_changed { glm::vec2 scale; };
}