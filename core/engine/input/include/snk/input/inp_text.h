#pragma once
#include <snk/input/inp_events.hpp>
#include <cstddef>
#include <cstdint>
#include <string>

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

		bool operator==(const text_event&) const = default;
	};

	// What one frame holds at most: more than a person types, and a bound for what a recording takes.
	inline constexpr std::size_t k_max_text_events = 256;
	inline constexpr std::size_t k_max_text_bytes = 4096;
}
