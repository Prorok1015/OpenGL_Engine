#pragma once
#include <snk/editor/edt_problem_list.h>
#include <filesystem>
#include <functional>
#include <string>

namespace edt
{
	// Hands the file of a compiler or CMake row to `open_file` (#1841), only a C++ or CMake file that lies, links
	// followed, inside `code_dir` and outside its ignored folders: a row's text must not open anything else. A relative
	// path is read from `code_dir`. Empty: handed over. Else why not, for the person.
	std::string open_code_row(const problem& row, const std::filesystem::path& code_dir,
		const std::function<std::string(const std::filesystem::path&)>& open_file);
}
