#pragma once

#include <cstddef>
#include <cstdint>

namespace rnd
{
	// The most codepoints a font charset may name: kerning pairs are asked for every pair of them (n * n, EPIC-68 section 4.1).
	// The worst case is 2048 * 2048, about 4.2 million FT_Get_Kerning calls, which is about 1.3 seconds per face in a Debug build.
	inline constexpr std::size_t k_max_charset_codepoints = 2048;

	// A run of Unicode codepoints, both ends included (`U+0020-007E`).
	struct codepoint_range
	{
		char32_t first = 0;
		char32_t last = 0;

		friend bool operator==(const codepoint_range&, const codepoint_range&) = default;
	};
}
