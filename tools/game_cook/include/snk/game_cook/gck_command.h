#pragma once
#include <snk/game_cook/gck_cook.h>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

// The command line of a cook: `editor --headless --project <dir> --package --cook-only [--allow-outdated] [--output <dir>]`.
namespace gck
{
	inline constexpr int k_exit_done = 0;
	// Nothing was started: bad arguments, a game module that is not loaded (main), a project or a folder that cannot be used.
	inline constexpr int k_exit_refused = 2;
	// The report names the errors in the data, or the pack could not be written.
	inline constexpr int k_exit_data = 4;

	struct cook_command
	{
		std::filesystem::path project;
		// Of the project; its file name is made from it.
		std::string project_name;
		std::filesystem::path engine_resources;
		// Where the pack and the reports go; empty: <project>/build/package.
		std::filesystem::path output;
		std::vector<declared_asset> declared;
		// cook_request::allow_outdated; the copy lies in <output>/.staging while the cook runs.
		bool allow_outdated = false;
	};

	// `name` as the name of a file on every platform: what Windows refuses becomes '_'.
	std::string package_file_name(std::string_view name);

	int exit_code_of(const cook_report& report);

	// Cooks to <output>/<package_file_name>.pak and writes report.json and report.md beside it, also after a failed cook.
	// Makes and writes nothing when the output lies where a cook may not write.
	// `print` gets the problems and the outcome, line by line; the log by default.
	int run_cook(const cook_command& command, const cook_context& context, const std::function<void(severity, std::string_view)>& print = {});
}
