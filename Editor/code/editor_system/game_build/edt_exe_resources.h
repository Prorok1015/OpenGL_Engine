#pragma once
#include <snk/project/prj_game_version.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The icon and version of a packaged game's executable (#224), written without the SDK's tools.
namespace edt
{
	using exe_version = prj::game_version;

	// An .ico file as the resources of an executable hold it: the group and the images it numbers from 1.
	struct icon_resources
	{
		std::vector<std::byte> group;
		std::vector<std::vector<std::byte>> images;
	};
	inline constexpr std::size_t k_max_icon_file = 8 * 1024 * 1024;
	// Nullopt: not an .ico file, its entries lie outside it, or it or its images together are too large.
	std::optional<icon_resources> parse_icon(std::span<const std::byte> ico);

	// The VS_VERSION_INFO resource of an executable named `product`.
	std::vector<std::byte> version_resource(const exe_version& version, std::u16string_view product);

	// Writes the icon (when given) and the version into `exe`; the reason it failed, or empty. Windows only: empty and
	// nothing written elsewhere.
	std::string stamp_executable(const std::filesystem::path& exe, const std::optional<std::filesystem::path>& icon,
		const exe_version& version, std::u16string_view product);
}
