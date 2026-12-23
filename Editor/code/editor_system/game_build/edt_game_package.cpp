#include "edt_game_package.h"
#include "edt_exe_resources.h"
#include "edt_path_text.h"
#include <snk/common/fs_paths.h>
#include <snk/game_cook/gck_command.h>
#include <snk/platform/plt_file_lock.h>
#include <snk/resource/res_pack.h>
#include <algorithm>
#include <array>
#include <format>
#include <fstream>
#include <string_view>
#include <system_error>

namespace fs = std::filesystem;

namespace
{
#ifdef _WIN32
	constexpr std::string_view k_exe_suffix = ".exe";
#else
	constexpr std::string_view k_exe_suffix = "";
#endif
	// What a package of any run may hold beside its executable and pack.
	constexpr std::array<std::string_view, 4> k_shipped_beside{ "msvcp140.dll", "vcruntime140.dll", "vcruntime140_1.dll",
		"THIRD_PARTY_NOTICES.md" };

	fs::path named(const std::string& name)
	{
		return fs_paths::path_from_utf8(name);
	}

	// Only an earlier package of this project, or an empty folder, is ever replaced: the output may be a folder the person
	// chose, with files of their own.
	bool replaceable(const fs::path& folder, const std::string& name)
	{
		std::error_code ec;
		if (!fs::is_directory(fs::symlink_status(folder, ec))) return false;
		if (fs::is_empty(folder, ec)) return !ec;
		const fs::path exe = named(name + std::string(k_exe_suffix));
		const fs::path pack = named(name + ".pak");
		if (!fs::is_regular_file(folder / exe, ec) || !res::pack_file::open(folder / pack).file) return false;
		for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
			const fs::path file = it->path().filename();
			const bool shipped = file == exe || file == pack
				|| std::ranges::any_of(k_shipped_beside, [&](std::string_view known) { return file == fs::path(known); });
			if (!shipped || !fs::is_regular_file(it->symlink_status(ec))) return false;
		}
		return !ec;
	}

	void write_text(const fs::path& file, std::string_view text)
	{
		std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
	}

	// Removes the staging folder however the pass ends.
	struct staging_folder
	{
		fs::path path;
		~staging_folder()
		{
			std::error_code ec;
			fs::remove_all(path, ec);
		}
	};
}

std::string edt::package_platform()
{
#ifdef _WIN32
	return "windows";
#else
	return "linux";
#endif
}

std::string edt::source_stamp(const fs::path& code_dir)
{
	std::vector<std::string> files;
	std::error_code ec;
	for (fs::recursive_directory_iterator it(code_dir, ec), end; !ec && it != end; it.increment(ec)) {
		std::error_code file_ec;
		if (!it->is_regular_file(file_ec)) continue;
		// The editor writes the person's presets while it builds.
		if (it->path().filename() == "CMakeUserPresets.json") continue;
		files.push_back(std::format("{} {} {}\n", utf8_of(it->path().lexically_relative(code_dir)), it->file_size(file_ec),
			it->last_write_time(file_ec).time_since_epoch().count()));
	}
	std::ranges::sort(files);
	std::string out;
	for (const std::string& file : files) out += file;
	return out;
}

edt::package_result edt::package_game(const package_request& request, const package_ports& ports, std::stop_token stop)
{
	package_result result;
	const auto fail = [&result](int code, std::string message) {
		result.code = code;
		result.message = std::move(message);
		return result;
	};
	const auto cancelled = [&] {
		result.cancelled = true;
		return fail(k_package_refused, "the packaging was cancelled; the previous package is unchanged");
	};
	const auto stage = [&ports](package_stage next) {
		if (ports.on_stage) ports.on_stage(next);
	};

	std::error_code ec;
	const std::string platform = package_platform();
	if (!request.platforms.empty() && std::ranges::find(request.platforms, platform) == request.platforms.end()) {
		return fail(k_package_refused, std::format("\"platforms\" of project.snkproj does not name '{}'", platform));
	}
	if (request.runtime_modules.size() != 1) {
		return fail(k_package_refused, std::format("a packaged game has one runtime module compiled in; the project has {}",
			request.runtime_modules.size()));
	}
	if (!fs::is_regular_file(request.sdk_dir / "snake_sdk_staticTargets.cmake", ec)) {
		return fail(k_package_refused, std::format("the SDK in '{}' has no static engine (snake_sdk_staticTargets.cmake)",
			utf8_of(request.sdk_dir)));
	}
	for (const fs::path& file : request.beside_exe) {
		if (!fs::is_regular_file(file, ec)) {
			return fail(k_package_refused, std::format("'{}', which a package carries, is not there", utf8_of(file)));
		}
	}
	if (request.icon && !fs::is_regular_file(*request.icon, ec)) {
		return fail(k_package_refused, std::format("\"package.icon\": no file '{}'", utf8_of(*request.icon)));
	}
	if (!request.version.empty() && !parse_exe_version(request.version)) {
		return fail(k_package_refused, std::format("\"package.version\" is '{}', not a.b.c or a.b.c.d", request.version));
	}
	if (const std::string why = gck::place_problem(request.output, request.content_roots, request.engine_resources); !why.empty()) {
		return fail(k_package_refused, why);
	}
	fs::create_directories(request.output, ec);
	if (ec) return fail(k_package_refused, std::format("'{}' cannot be made: {}", utf8_of(request.output), ec.message()));
	std::string lock_error;
	const auto lock = platform::file_lock::try_acquire(request.output, ".package.lock", &lock_error);
	if (!lock) {
		return fail(k_package_refused, lock_error.empty() ? "another packaging into this folder runs" : lock_error);
	}

	const std::string name = gck::package_file_name(request.project_name);
	const fs::path folder = request.output / named(name);
	const fs::path previous = request.output / named(".previous-" + name);
	const fs::path exe_name = named(name + std::string(k_exe_suffix));
	result.folder = folder;
	// A run that ended between the two renames of the replacement left the package aside.
	if (fs::exists(previous, ec)) {
		if (!fs::exists(folder, ec)) {
			fs::rename(previous, folder, ec);
			if (ec) return fail(k_package_refused, std::format("'{}' cannot be put back: {}", utf8_of(previous), ec.message()));
		} else if (replaceable(previous, name)) {
			fs::remove_all(previous, ec);
		} else {
			return fail(k_package_refused, std::format("'{}' is in the way", utf8_of(previous)));
		}
	}
	const auto folder_problem = [&]() -> std::string {
		std::error_code exists_ec;
		if (!fs::exists(folder, exists_ec)) return {};
		if (ports.is_running && ports.is_running(folder / exe_name)) {
			return "the packaged game is running: close it and package again";
		}
		if (!replaceable(folder, name)) {
			return std::format("'{}' holds something that is not an earlier package of this game: it is left as it is", utf8_of(folder));
		}
		return {};
	};
	if (const std::string why = folder_problem(); !why.empty()) return fail(k_package_refused, why);

	// Inside the output, so the renames stay on one volume.
	const staging_folder staging{ request.output / ".staging" };
	fs::remove_all(staging.path, ec);
	const fs::path staged = staging.path / named(name);
	fs::create_directories(staged, ec);
	if (ec) return fail(k_package_refused, std::format("'{}' cannot be made: {}", utf8_of(staged), ec.message()));

	const fs::path code = request.root / "code";
	const std::string sources = request.sources_before ? *request.sources_before : source_stamp(code);
	if (ports.build_module) {
		stage(package_stage::module_build);
		const std::string why = ports.build_module(stop);
		if (stop.stop_requested()) return cancelled();
		if (!why.empty()) return fail(k_package_build, why);
	}
	stage(package_stage::host_build);
	const auto built = ports.build_host(stop);
	if (stop.stop_requested()) return cancelled();
	if (const std::string* why = std::get_if<std::string>(&built)) return fail(k_package_build, *why);
	// The cook checks the data against the module of the editor: the game must be built from the same sources.
	if (source_stamp(code) != sources) {
		return fail(k_package_refused, "the sources in code/ changed while the game was built: package again");
	}

	stage(package_stage::cook);
	result.report = ports.cook(staged / named(name + ".pak"), stop);
	write_text(request.output / "report.json", gck::report_json(*result.report));
	write_text(request.output / "report.md", gck::report_markdown(*result.report));
	if (stop.stop_requested() || result.report->status == gck::cook_status::cancelled) return cancelled();
	if (result.report->status != gck::cook_status::ok) {
		return fail(k_package_data, std::format("the data has {} error(s): see '{}'", result.report->count(gck::severity::error),
			utf8_of(request.output / "report.md")));
	}

	stage(package_stage::assemble);
	const fs::path exe = staged / exe_name;
	fs::copy_file(std::get<fs::path>(built), exe, ec);
	if (ec) return fail(k_package_build, std::format("the executable cannot be copied: {}", ec.message()));
	for (const fs::path& file : request.beside_exe) {
		fs::copy_file(file, staged / file.filename(), ec);
		if (ec) return fail(k_package_build, std::format("'{}' cannot be copied: {}", utf8_of(file), ec.message()));
	}
	if (ports.stamp) {
		if (const std::string why = ports.stamp(exe, request); !why.empty()) return fail(k_package_build, why);
	}

	stage(package_stage::trial_run);
	const std::string failed_run = ports.trial_run(exe, stop);
	if (stop.stop_requested()) return cancelled();
	if (!failed_run.empty()) return fail(k_package_run, failed_run);

	// From here a cancel is not taken: the two renames are done or undone together.
	stage(package_stage::replace);
	if (const std::string why = folder_problem(); !why.empty()) return fail(k_package_refused, why);
	const bool had_previous = fs::exists(folder, ec);
	if (had_previous) {
		fs::rename(folder, previous, ec);
		if (ec) return fail(k_package_refused, std::format("'{}' cannot be replaced: {}", utf8_of(folder), ec.message()));
	}
	fs::rename(staged, folder, ec);
	if (ec) {
		const std::string why = ec.message();
		if (had_previous) fs::rename(previous, folder, ec);
		return fail(k_package_refused, std::format("the new package cannot be put at '{}': {}", utf8_of(folder), why));
	}
	fs::remove_all(previous, ec);
	result.code = k_package_done;
	result.message = std::format("the game is packaged in '{}'", utf8_of(folder));
	return result;
}
