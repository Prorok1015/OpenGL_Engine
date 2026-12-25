#pragma once
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

namespace edt
{
	// Why the editor may not empty, write or delete in `folder` of the project, or nothing. A project is a folder someone else
	// may have made: with `.cache` or a folder in it a link, that would reach outside the project (#936). Every folder on the way
	// must be a plain folder, and the folder must really be where its name says (which also catches what a look at each name
	// misses). `what` names it to the person ("the play profile").
	std::optional<std::string> project_folder_problem(const std::filesystem::path& project_root, const std::filesystem::path& folder,
		std::string_view what);
}
