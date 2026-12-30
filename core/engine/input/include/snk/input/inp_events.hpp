#pragma once
#include <snk/core_input/inp_keyboard_event.hpp>
#include <snk/core_input/inp_gamepad.hpp>
#include <glm/glm.hpp>
#include <array>
#include <cstdint>
#include <type_traits>
#include <vector>

namespace inp
{
	using KEYBOARD_BUTTONS = core::inp::KEYBOARD_BUTTONS;
	using MOUSE_BUTTONS = core::inp::MOUSE_BUTTONS;
	using GAMEPAD_BUTTONS = core::inp::GAMEPAD_BUTTONS;
	using GAMEPAD_AXES = core::inp::GAMEPAD_AXES;
	using GAMEPAD_AXIS_IDS = core::inp::GAMEPAD_AXIS_IDS;
	using gamepad_state = core::inp::gamepad_state;
	using gamepad_config = core::inp::gamepad_config;
	using KEY_ACTION = core::inp::KEY_ACTION;

	struct input_state {
		std::array<bool, (std::underlying_type_t<KEYBOARD_BUTTONS>)KEYBOARD_BUTTONS::COUNT> keyboard{ false };
		std::array<bool, (std::underlying_type_t<MOUSE_BUTTONS>)MOUSE_BUTTONS::COUNT> mouse{ false };
		glm::vec2 mouse_pos{};
		glm::vec2 mouse_prev{};
		glm::vec2 mouse_dir{};
		glm::vec2 scroll{};
		// The first gamepad, its axes past the project's dead zone: all zero and not connected without a device, without
		// the focus of the window, and in a world the keys do not reach.
		gamepad_state gamepad{};
		// Where a gamepad axis counts as pressed for a binding that names no threshold (gamepad_config of the project). Takes
		// the place of a reserved word: aligned as one, so the type keeps its size for the module layout key.
		alignas(8) float gamepad_press_threshold = gamepad_config{}.press_threshold;
		std::uint32_t reserved_word = 0;
		std::array<std::uint64_t, 3> reserved{};
	};

	// World ctx written by the game: hide the cursor and keep it in the window, so the mouse turns a view (#2248). Kept while
	// the set plays and the game is under the cursor; Pause, Stop and the loss of the window's focus let it go, and so does
	// Escape, after which a click in the game takes it again.
	struct cursor_request
	{
		bool capture = false;
		// Written by the engine: whether the cursor is held now.
		bool held = false;
		std::array<std::uint64_t, 2> reserved{};
	};

	// Per-world flag: set by viewport panels to gate camera input.
	// Default active=true so worlds without an explicit panel still work.
	struct input_focus { bool active = true; };

	// ctx resource written by a UI context's systems: where on screen the context takes the mouse
	// (rects {x0, y0, x1, y1} in framebuffer pixels, bounds included, from its layout of the
	// previous frame) and whether it takes the keyboard (a focused text field, a modal).
	// gs::route_input reads it; contexts without it capture nothing.
	struct input_capture
	{
		std::vector<glm::ivec4> regions;
		bool keyboard = false;
	};
}