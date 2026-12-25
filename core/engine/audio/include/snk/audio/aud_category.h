#pragma once
#include <cstddef>
#include <cstdint>

namespace aud
{
	// What the player sets a volume for (EPIC-75 section 10).
	enum class category : std::uint8_t { music, sfx, ui, voice };
	inline constexpr std::size_t k_category_count = 4;
}
