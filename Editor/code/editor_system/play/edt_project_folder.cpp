#include "edt_project_folder.h"
#include <snk/common/fs_paths.h>
#include <format>
#include <system_error>

namespace fs = std::filesystem;

std::optional<std::string> edt::project_folder_problem(const fs::path& project_root, const fs::path& folder, std::string_view what)
{
	if (project_root.empty()) return std::format("the project folder is not known: {} is not used", what);
	std::error_code ec;
	const fs::path real_root = fs::canonical(project_root, ec);
	if (ec) return std::string{ "the project folder cannot be resolved" };
	const fs::path relative = folder.lexically_normal().lexically_relative(project_root.lexically_normal());
	if (relative.empty() || *relative.begin() == fs::path{ ".." } || relative == fs::path{ "." }) {
		return std::format("{} is not inside the project folder", what);
	}
	fs::path at = project_root;
	for (const fs::path& part : relative) {
		at /= part;
		const fs::file_status status = fs::symlink_status(at, ec);
		if (status.type() == fs::file_type::not_found) break;
		if (ec || !fs::is_directory(status)) {
			return std::format("'{}' of the project is not a plain folder (a link?): {} under it is not used",
				fs_paths::generic_utf8_of(at.lexically_relative(project_root)), what);
		}
	}
	const fs::path real = fs::weakly_canonical(folder, ec);
	if (ec || real == real_root || !fs_paths::is_inside(real_root, real)) {
		return std::format("{} is not really inside the project folder: it is not used", what);
	}
	// Inside is not enough: a folder that exists has to be the one at its own place, not another one reached by a link.
	if (fs::exists(real, ec) && !fs::equivalent(real, real_root / relative, ec)) {
		return std::format("{} is not at its own place in the project folder: it is not used", what);
	}
	return std::nullopt;
}
