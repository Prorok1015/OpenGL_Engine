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
		// What Ctrl+C or Ctrl+X took.
		std::string copied;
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

	// The character boundary of `value` nearest to `x` from its start; `width` measures a part of the value from the start
	// and grows with it. A binary search: a measure lays out the text, and a long line has thousands of boundaries.
	template<class Width>
	std::size_t boundary_nearest(std::string_view value, float x, const Width& width)
	{
		// The last boundary known to be left of `x`, and the first known not to be.
		std::size_t below = 0;
		float below_width = 0.f;
		std::size_t above = value.size();
		float above_width = width(value);
		if (x >= above_width) return above;
		while (next_character(value, below) < above) {
			std::size_t middle = boundary_at(value, below + (above - below) / 2);
			if (middle <= below) middle = next_character(value, below);
			const float measured = width(value.substr(0, middle));
			if (measured <= x) {
				below = middle;
				below_width = measured;
			} else {
				above = middle;
				above_width = measured;
			}
		}
		return x < (below_width + above_width) * 0.5f ? below : above;
	}

	// Takes out what a field cannot hold: control characters, line breaks among them, and bytes that are no UTF-8.
	inline void clean_text(std::string& value)
	{
		std::size_t kept = 0;
		for (std::size_t at = 0; at < value.size();) {
			const auto lead = static_cast<unsigned char>(value[at]);
			const std::size_t length = lead < 0x80 ? 1 : (lead >> 5) == 0x6 ? 2 : (lead >> 4) == 0xE ? 3 : (lead >> 3) == 0x1E ? 4 : 0;
			char32_t codepoint = length == 1 ? lead : lead & (0x7F >> length);
			std::size_t read = 1;
			for (; read < length && at + read < value.size() && is_continuation(value[at + read]); ++read) {
				codepoint = (codepoint << 6) | (static_cast<unsigned char>(value[at + read]) & 0x3F);
			}
			constexpr char32_t smallest[] = { 0, 0, 0x80, 0x800, 0x10000 };
			const bool valid = length != 0 && read == length && codepoint >= smallest[length] && codepoint <= 0x10FFFF
				&& (codepoint < 0xD800 || codepoint > 0xDFFF);
			const bool control = codepoint < 0x20 || (codepoint >= 0x7F && codepoint <= 0x9F);
			if (valid && !control) {
				for (std::size_t i = 0; i < length; ++i) value[kept++] = value[at + i];
			}
			at += valid ? length : 1;
		}
		value.resize(kept);
	}

	// Cuts `value` to `max_length` characters and brings the offsets to boundaries of what is left.
	inline void fit_text(std::string& value, std::uint32_t max_length, ui_text_edit& edit)
	{
		clean_text(value);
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
			case KEYBOARD_BUTTONS::C:
			case KEYBOARD_BUTTONS::X: {
				if (!control || !selected) break;
				const auto [first, last] = std::minmax(edit.cursor, edit.anchor);
				result.copied = value.substr(first, last - first);
				if (event.key == KEYBOARD_BUTTONS::X) result.changed = erase_selection(value, edit) || result.changed;
				break;
			}
			case KEYBOARD_BUTTONS::ENTER:
			case KEYBOARD_BUTTONS::KP_ENTER: result.submitted = true; break;
			case KEYBOARD_BUTTONS::ESCAPE: result.cancelled = true; break;
			// Paste comes as characters from the host.
			default: break;
			}
		}
		return result;
	}
}
