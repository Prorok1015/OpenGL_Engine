#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <string_view>
#include <snk/common/snk_api.h>

// Base only (include_base/, not installed in the SDK).
namespace prj
{
	using game_version = std::array<std::uint16_t, 4>;

	inline constexpr std::string_view k_game_version_form = "a.b.c or a.b.c.d";

	// "package.version" of the manifest: "a.b.c" or "a.b.c.d", each 0..65535, what the properties of a Windows .exe hold.
	SNK_API std::optional<game_version> parse_game_version(std::string_view text);
}
