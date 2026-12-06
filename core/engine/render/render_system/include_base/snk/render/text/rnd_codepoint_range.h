#pragma once

#include <cstdint>

namespace rnd
{
	// A run of Unicode codepoints, both ends included (`U+0020-007E`).
	struct codepoint_range
	{
		char32_t first = 0;
		char32_t last = 0;

		friend bool operator==(const codepoint_range&, const codepoint_range&) = default;
	};
}
