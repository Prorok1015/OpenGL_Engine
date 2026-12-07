#pragma once

#include <cstdint>
#include <memory_resource>
#include <string>
#include <string_view>

// UTF-8 as the layout and the shaper read it (EPIC-68 section 4.4): both must split a text into the same characters.
namespace rnd::utf8
{
	inline constexpr char32_t k_replacement = 0xFFFD;

	struct decoded
	{
		char32_t codepoint = 0;
		std::uint32_t length = 0;
	};

	inline bool between(std::uint8_t value, std::uint8_t low, std::uint8_t high)
	{
		return value >= low && value <= high;
	}

	// One U+FFFD per maximal invalid subpart, as the Unicode standard recommends (section 3.9): an incomplete sequence
	// is one replacement, a stray byte is one replacement.
	inline decoded decode_one(std::string_view text, std::size_t at)
	{
		const auto byte = [&](std::size_t index) { return static_cast<std::uint8_t>(text[index]); };
		const std::uint8_t lead = byte(at);
		if (lead < 0x80) {
			return { lead, 1 };
		}
		std::uint32_t trailing = 0;
		char32_t codepoint = 0;
		std::uint8_t low = 0x80;
		std::uint8_t high = 0xBF;
		if (between(lead, 0xC2, 0xDF)) {
			trailing = 1;
			codepoint = lead & 0x1Fu;
		} else if (between(lead, 0xE0, 0xEF)) {
			trailing = 2;
			codepoint = lead & 0x0Fu;
			low = lead == 0xE0 ? 0xA0 : 0x80;	// overlong
			high = lead == 0xED ? 0x9F : 0xBF;	// surrogates
		} else if (between(lead, 0xF0, 0xF4)) {
			trailing = 3;
			codepoint = lead & 0x07u;
			low = lead == 0xF0 ? 0x90 : 0x80;	// overlong
			high = lead == 0xF4 ? 0x8F : 0xBF;	// past U+10FFFF
		} else {
			return { k_replacement, 1 };
		}
		std::uint32_t length = 1;
		for (std::uint32_t k = 0; k < trailing; ++k) {
			const std::size_t index = at + length;
			if (index >= text.size() || !between(byte(index), low, high)) {
				return { k_replacement, length };
			}
			codepoint = (codepoint << 6) | (byte(index) & 0x3Fu);
			++length;
			low = 0x80;
			high = 0xBF;
		}
		return { codepoint, length };
	}

	inline void append(std::pmr::string& out, char32_t codepoint)
	{
		const auto put = [&](std::uint32_t value) { out.push_back(static_cast<char>(value)); };
		const auto cp = static_cast<std::uint32_t>(codepoint);
		if (cp < 0x80) {
			put(cp);
		} else if (cp < 0x800) {
			put(0xC0 | (cp >> 6));
			put(0x80 | (cp & 0x3F));
		} else if (cp < 0x10000) {
			put(0xE0 | (cp >> 12));
			put(0x80 | ((cp >> 6) & 0x3F));
			put(0x80 | (cp & 0x3F));
		} else {
			put(0xF0 | (cp >> 18));
			put(0x80 | ((cp >> 12) & 0x3F));
			put(0x80 | ((cp >> 6) & 0x3F));
			put(0x80 | (cp & 0x3F));
		}
	}

	inline bool combining_mark(char32_t cp)
	{
		return (cp >= 0x0300 && cp <= 0x036F) || (cp >= 0x1AB0 && cp <= 0x1AFF) || (cp >= 0x1DC0 && cp <= 0x1DFF)
			|| (cp >= 0x20D0 && cp <= 0x20FF) || (cp >= 0xFE20 && cp <= 0xFE2F);
	}
}
