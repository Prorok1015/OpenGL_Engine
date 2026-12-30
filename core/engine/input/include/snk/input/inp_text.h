#pragma once
#include <snk/input/inp_events.hpp>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace inp
{
	namespace text_modifier
	{
		inline constexpr std::uint8_t shift = 1u << 0;
		inline constexpr std::uint8_t control = 1u << 1;
	}

	// One thing typed in a frame, in the order it came (#2249): characters the platform resolved for the layout, or a key
	// that edits text, pressed or repeated while held.
	struct text_event
	{
		enum class kind : std::uint8_t { characters, key };

		kind what = kind::characters;
		// Of a key: text_modifier bits held with it.
		std::uint8_t modifiers = 0;
		KEYBOARD_BUTTONS key{};
		// Of characters: UTF-8 without control characters.
		std::string characters{};
		// Room for later kinds (IME, #2257): the type is in the module layout key.
		std::array<std::uint64_t, 2> reserved{};

		bool operator==(const text_event&) const = default;
	};

	// World ctx of a world that takes the keyboard: what was typed for it this frame. Written by gs::route_input, empty in the
	// frames nothing was typed; a world that never took text has none.
	struct text_input
	{
		std::vector<text_event> events{};
		// Text an input method is still composing (#2257): empty until it is written.
		std::string composition{};
		// What a text field copied or cut: gs::route_input takes it to the host's clipboard in the next frame.
		std::string copied{};
		std::array<std::uint64_t, 2> reserved{};
	};

	// What one frame holds at most: more than a person types, and a bound for what a recording takes.
	inline constexpr std::size_t k_max_text_events = 256;
	inline constexpr std::size_t k_max_text_bytes = 4096;
}
