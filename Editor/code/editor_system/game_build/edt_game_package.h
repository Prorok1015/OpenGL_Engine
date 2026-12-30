#pragma once
#include <snk/editor/edt_problem_list.h>
#include <snk/game_cook/gck_cook.h>
#include <snk/platform/plt_file_lock.h>
#include <chrono>
#include <filesystem>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

// "Package Game" (#224, EPIC-71 section 7): one pass for the editor, the agent's command and the console. No ImGui.
namespace edt
{
	// The exit codes of `editor --headless --package` (EPIC-71 7.1).
	inline constexpr int k_package_done = 0;
	inline constexpr int k_package_refused = 2;
	inline constexpr int k_package_data = 4;
	inline constexpr int k_package_build = 5;
	inline constexpr int k_package_run = 6;

	inline constexpr std::chrono::seconds k_package_trial_limit{ 120 };

	enum class package_stage { module_build, host_build, cook, assemble, trial_run, replace };

	struct package_request
	{
		// The folder of project.snkproj.
		std::filesystem::path root;
		std::string project_name;
		// The manifest's "platforms"; empty: any.
		std::vector<std::string> platforms;
		std::vector<std::string> runtime_modules;
		// Absolute. The package is <output>/<name>/; the reports of the cook lie in <output>/.
		std::filesystem::path output;
		std::vector<std::filesystem::path> content_roots;
		std::filesystem::path engine_resources;
		std::filesystem::path sdk_dir;
		// Copied beside the executable: the C++ runtime (Windows).
		std::vector<std::filesystem::path> beside_exe;
		// The editor's THIRD_PARTY_NOTICES.md and the folder of the texts it refers to, <licenses>/<id>/<file>: one file beside
		// the executable, so that a player has every text (#2296).
		std::filesystem::path notices;
		std::filesystem::path licenses;
		// "package.icon" and "package.version" of the manifest.
		std::optional<std::filesystem::path> icon;
		std::string version;
		// source_stamp() from before the module was built, when the caller built it; else taken here.
		std::optional<std::string> sources_before;
	};

	struct package_ports
	{
		// The editor's module, so the cook knows the types; the reason it failed, or empty. Null: the caller built it.
		std::function<std::string(std::stop_token)> build_module;
		// The shipping executable, or why there is none.
		std::function<std::variant<std::filesystem::path, std::string>(std::stop_token)> build_host;
		std::function<gck::cook_report(const std::filesystem::path& pack, std::stop_token)> cook;
		// Icon and version into the copy of the executable; the reason it failed, or empty. Null: nothing is stamped.
		std::function<std::string(const std::filesystem::path& exe, const package_request&)> stamp;
		// Runs the packaged game until its start level loaded; the reason it failed, or empty.
		std::function<std::string(const std::filesystem::path& exe, std::stop_token)> trial_run;
		std::function<bool(const std::filesystem::path& exe)> is_running;
		std::function<void(package_stage)> on_stage;
	};

	struct package_result
	{
		int code = k_package_refused;
		bool cancelled = false;
		std::string message;
		std::filesystem::path folder;
		std::optional<gck::cook_report> report;
		// What the compiler and CMake said about a build that failed, for a caller that asked build_preset for it.
		std::vector<problem> build_problems;
	};

	// "windows" or "linux", as "platforms" of the manifest names them.
	std::string package_platform();
	// A release DLL of the Microsoft C++ runtime, by its file name; the debug ones may not be given to players.
	bool is_cpp_runtime_file(std::string_view name);
	// What a game built with MSVC may load of it: every such file of `bin`, the editor's own folder. The ones no game runs
	// without are listed even when they are not there, so the package is refused with their name.
	std::vector<std::filesystem::path> cpp_runtime_files(const std::filesystem::path& bin);
	// The files of <code_dir> with their sizes and times: what tells that the sources moved between two builds.
	std::string source_stamp(const std::filesystem::path& code_dir);

	// One packaging of a project at a time, whatever its output: they share build/. Held from before the module is built.
	std::optional<platform::file_lock> lock_packaging(const std::filesystem::path& root, std::string& why);
	// Why the request is refused before anything is built or written, or empty. package_game asks it first; a caller that
	// builds the module itself asks before that build.
	std::string package_refusal(const package_request& request, const std::function<bool(const std::filesystem::path& exe)>& is_running);

	// Blocks; any thread. A failure or a cancel at any step leaves the previous package as it was.
	package_result package_game(const package_request& request, const package_ports& ports, std::stop_token stop);
}
