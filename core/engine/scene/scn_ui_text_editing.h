#pragma once
#include <snk/scene/ui/scn_ui_text_input.h>
#include <snk/input/inp_text.h>
#include <algorithm>
#include <cstddef>
#include <span>
#include <string>
#include <string_view>

// The editing of one line, apart from the world it is in.
namespace scn::detail
{
	struct text_edit_result
	{
		bool changed = false;
		bool submitted = false;
		bool cancelled = false;
	};

	inline bool is_continuation(char byte) { return (static_cast<unsigned char>(byte) & 0xC0) == 0x80; }

	inline std::size_t boundary_at(std::string_view text, std::size_t at)
	{
		at = std::min(at, text.size());
		while (at > 0 && at < text.size() && is_continuation(text[at])) --at;
		return at;
	}

	inline std::size_t previous_character(std::string_view text, std::size_t at)
	{
		if (at == 0) return 0;
		return boundary_at(text, at - 1);
	}

	inline std::size_t next_character(std::string_view text, std::size_t at)
	{
		if (at >= text.size()) return text.size();
		++at;
		while (at < text.size() && is_continuation(text[at])) ++at;
		return at;
	}

	inline std::size_t characters_in(std::string_view text)
	{
		return static_cast<std::size_t>(std::ranges::count_if(text, [](char byte) { return !is_continuation(byte); }));
	}

	// The start of the word left of `at`, and the start of the next one right of it.
	inline std::size_t previous_word(std::string_view text, std::size_t at)
	{
		while (at > 0 && text[at - 1] == ' ') --at;
		while (at > 0 && text[at - 1] != ' ') --at;
		return at;
	}

	inline std::size_t next_word(std::string_view text, std::size_t at)
	{
		while (at < text.size() && text[at] != ' ') ++at;
		while (at < text.size() && text[at] == ' ') ++at;
		return at;
	}

	// Cuts `value` to `max_length` characters and brings the offsets to boundaries of what is left.
	inline void fit_text(std::string& value, std::uint32_t max_length, ui_text_edit& edit)
	{
		if (max_length != 0) {
			std::size_t end = 0;
			for (std::uint32_t i = 0; i < max_length && end < value.size(); ++i) end = next_character(value, end);
			value.resize(end);
		}
		edit.cursor = static_cast<std::uint32_t>(boundary_at(value, edit.cursor));
		edit.anchor = static_cast<std::uint32_t>(boundary_at(value, edit.anchor));
	}

	inline bool erase_selection(std::string& value, ui_text_edit& edit)
	{
		if (edit.cursor == edit.anchor) return false;
		const auto [first, last] = std::minmax(edit.cursor, edit.anchor);
		value.erase(first, last - first);
		edit.cursor = edit.anchor = first;
		return true;
	}

	inline text_edit_result edit_text(std::string& value, std::uint32_t max_length, ui_text_edit& edit, std::span<const inp::text_event> typed)
	{
		using inp::KEYBOARD_BUTTONS;
		text_edit_result result;
		fit_text(value, max_length, edit);
		const auto place = [&edit](std::size_t at, bool extend) {
			edit.cursor = static_cast<std::uint32_t>(at);
			if (!extend) edit.anchor = edit.cursor;
		};
		for (const inp::text_event& event : typed) {
			if (event.what == inp::text_event::kind::characters) {
				result.changed = erase_selection(value, edit) || result.changed;
				std::string_view insert = event.characters;
				if (max_length != 0) {
					const std::size_t held = characters_in(value);
					std::size_t end = 0;
					for (std::size_t i = held; i < max_length && end < insert.size(); ++i) end = next_character(insert, end);
					insert = insert.substr(0, end);
				}
				value.insert(edit.cursor, insert);
				place(edit.cursor + insert.size(), false);
				result.changed = result.changed || !insert.empty();
				continue;
			}
			const bool shift = (event.modifiers & inp::text_modifier::shift) != 0;
			const bool control = (event.modifiers & inp::text_modifier::control) != 0;
			const bool selected = edit.cursor != edit.anchor;
			const std::size_t at = edit.cursor;
			switch (event.key) {
			case KEYBOARD_BUTTONS::LEFT:
				if (selected && !shift) place(std::min(edit.cursor, edit.anchor), false);
				else place(control ? previous_word(value, at) : previous_character(value, at), shift);
				break;
			case KEYBOARD_BUTTONS::RIGHT:
				if (selected && !shift) place(std::max(edit.cursor, edit.anchor), false);
				else place(control ? next_word(value, at) : next_character(value, at), shift);
				break;
			case KEYBOARD_BUTTONS::HOME:
			case KEYBOARD_BUTTONS::UP: place(0, shift); break;
			case KEYBOARD_BUTTONS::END:
			case KEYBOARD_BUTTONS::DOWN: place(value.size(), shift); break;
			case KEYBOARD_BUTTONS::BACKSPACE:
			case KEYBOARD_BUTTONS::DELETE: {
				if (!selected) {
					const bool back = event.key == KEYBOARD_BUTTONS::BACKSPACE;
					const std::size_t to = back ? (control ? previous_word(value, at) : previous_character(value, at))
						: (control ? next_word(value, at) : next_character(value, at));
					edit.anchor = static_cast<std::uint32_t>(to);
				}
				result.changed = erase_selection(value, edit) || result.changed;
				break;
			}
			case KEYBOARD_BUTTONS::A:
				if (control) {
					edit.anchor = 0;
					place(value.size(), true);
				}
				break;
			case KEYBOARD_BUTTONS::ENTER:
			case KEYBOARD_BUTTONS::KP_ENTER: result.submitted = true; break;
			case KEYBOARD_BUTTONS::ESCAPE: result.cancelled = true; break;
			// Paste comes as characters from the host; copy and cut are not done yet.
			default: break;
			}
		}
		return result;
	}
}
