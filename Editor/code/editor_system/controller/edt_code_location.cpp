#include "edt_code_location.h"
#include "edt_code_commands.h"
#include "edt_path_text.h"
#include <snk/common/fs_paths.h>
#include <snk/project/prj_code.h>
#include <format>
#include <system_error>

namespace fs = std::filesystem;

namespace
{
	// By identity, not by text: a compiler may print another case or a short name of the same folder.
	bool inside_code(const fs::path& file, const fs::path& code_dir)
	{
		std::error_code ec;
		for (fs::path folder = file.parent_path(); folder != folder.parent_path(); folder = folder.parent_path()) {
			if (fs::equivalent(folder, code_dir, ec)) return true;
			if (prj::is_code_ignored_dir(edt::utf8_of(folder.filename()))) return false;
		}
		return false;
	}
}

std::string edt::open_code_row(const problem& row, const fs::path& code_dir,
	const std::function<std::string(const fs::path&)>& open_file)
{
	if (row.file.empty()) return "this row names no file";
	if (!is_valid_utf8(row.file)) return "the file of this row is not named in UTF-8, so it cannot be found";
	fs::path named = fs_paths::path_from_utf8(row.file);
	if (named.is_relative()) named = code_dir / named;
	std::error_code ec;
	const fs::path file = fs::canonical(named, ec);
	if (ec || !fs::is_regular_file(file, ec)) return std::format("'{}' is not a file here", row.file);
	if (!inside_code(file, code_dir)) {
		return std::format("'{}' is not a file of the project's code/ folder: the editor opens only those", row.file);
	}
	if (prj::code_category_of(edt::utf8_of(file.filename())) == prj::code_category::other) {
		return std::format("'{}' is not a C++ or CMake file", row.file);
	}
	return open_file ? open_file(file) : std::string("opening files is not available here");
}
