#pragma once
#include <optional>
#include <string>
#include <string_view>

namespace edt
{
	struct manifest_patch_result
	{
		std::string text;
		// Set when `text` could not be changed; `text` is then empty.
		std::string error;
	};

	// Adds, replaces or (nullopt) removes the string member `key` of the object in `text`, keeping every other byte, so a
	// manifest a person laid out stays as they wrote it.
	manifest_patch_result set_manifest_string(std::string_view text, std::string_view key, std::optional<std::string_view> value);
	// The same for a member of the object member `object`, which is made when there is none and goes with its last member.
	manifest_patch_result set_manifest_string_in(std::string_view text, std::string_view object, std::string_view key,
		std::optional<std::string_view> value);
	// The same as set_manifest_string for a number.
	manifest_patch_result set_manifest_number(std::string_view text, std::string_view key, std::optional<float> value);
}
