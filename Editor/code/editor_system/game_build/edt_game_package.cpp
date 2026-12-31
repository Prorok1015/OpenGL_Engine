#include "edt_game_package.h"
#include "edt_exe_resources.h"
#include "edt_path_text.h"
#include <snk/common/fs_paths.h>
#include <snk/game_cook/gck_command.h>
#include <snk/platform/plt_file_lock.h>
#include <snk/project/prj_cmake_presets.h>
#include <snk/resource/res_pack.h>
#include <boost/json.hpp>
#include <algorithm>
#include <format>
#include <fstream>
#include <iterator>
#include <string_view>
#include <system_error>
#include <utility>

namespace fs = std::filesystem;

namespace
{
#ifdef _WIN32
	constexpr std::string_view k_exe_suffix = ".exe";
#else
	constexpr std::string_view k_exe_suffix = "";
#endif
	constexpr std::string_view k_notices_name = "THIRD_PARTY_NOTICES.md";
	// Inside the output, so the renames stay on one volume; the file in it says the folder is this command's to empty.
	constexpr std::string_view k_staging_name = ".snk-package-staging";
	constexpr std::string_view k_staging_mark = "made-by-package-game";

	fs::path named(const std::string& name)
	{
		return fs_paths::path_from_utf8(name);
	}

	// Nothing but files a package of this game holds.
	bool only_package_files(const fs::path& folder, const std::string& name)
	{
		std::error_code ec;
		if (!fs::is_directory(fs::symlink_status(folder, ec))) return false;
		const fs::path exe = named(name + std::string(k_exe_suffix));
		const fs::path pack = named(name + ".pak");
		for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
			const fs::path file = it->path().filename();
			const bool shipped = file == exe || file == pack || file == fs::path(k_notices_name)
				|| edt::is_cpp_runtime_file(edt::utf8_of(file));
			if (!shipped || !fs::is_regular_file(it->symlink_status(ec))) return false;
		}
		return !ec;
	}

	// Only an earlier package of this project, or an empty folder, is ever replaced: the output may be a folder the person
	// chose, with files of their own.
	bool replaceable(const fs::path& folder, const std::string& name)
	{
		std::error_code ec;
		if (!fs::is_directory(fs::symlink_status(folder, ec))) return false;
		if (fs::is_empty(folder, ec)) return !ec;
		return only_package_files(folder, name) && fs::is_regular_file(folder / named(name + std::string(k_exe_suffix)), ec)
			&& res::pack_file::open(folder / named(name + ".pak")).file != nullptr;
	}

	std::string read_start(const fs::path& file, std::size_t limit)
	{
		std::ifstream in(file, std::ios::binary);
		std::string text(limit, '\0');
		in.read(text.data(), static_cast<std::streamsize>(limit));
		text.resize(static_cast<std::size_t>(in.gcount()));
		return text;
	}

	// report.json and report.md are replaced only when a cook wrote them.
	std::string foreign_report(const fs::path& output)
	{
		std::error_code ec;
		const fs::path json_file = output / "report.json";
		if (fs::exists(json_file, ec)) {
			std::ifstream in(json_file, std::ios::binary);
			const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
			boost::system::error_code parse_ec;
			const boost::json::value document = boost::json::parse(text, parse_ec);
			if (parse_ec || !document.is_object() || !document.as_object().contains("report_format")) {
				return std::format("'{}' is not a report of a cook: it is left as it is", edt::utf8_of(json_file));
			}
		}
		const fs::path text_file = output / "report.md";
		if (fs::exists(text_file, ec) && !read_start(text_file, 10).starts_with("# Cook of ")) {
			return std::format("'{}' is not a report of a cook: it is left as it is", edt::utf8_of(text_file));
		}
		return {};
	}

	std::string lowered(std::string name)
	{
		std::ranges::transform(name, name.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
		return name;
	}

	// A name whose folder would be one of this command's own in the output.
	bool reserved_name(std::string name)
	{
		name = lowered(std::move(name));
		return name.empty() || name.starts_with('.') || name == "report.json" || name == "report.md";
	}

	void write_text(const fs::path& file, std::string_view text)
	{
		std::ofstream(file, std::ios::binary | std::ios::trunc) << text;
	}

	std::vector<fs::path> licence_files(const fs::path& licenses)
	{
		std::vector<fs::path> files;
		std::error_code ec;
		for (fs::recursive_directory_iterator it(licenses, ec), end; !ec && it != end; it.increment(ec)) {
			std::error_code file_ec;
			if (it->is_regular_file(file_ec)) files.push_back(it->path());
		}
		if (ec) files.clear();
		std::ranges::sort(files);
		return files;
	}

	// The reason it failed, or empty.
	std::string write_notices(const fs::path& notices, const fs::path& licenses, const fs::path& file)
	{
		std::ofstream out(file, std::ios::binary | std::ios::trunc);
		const auto append = [&out](const fs::path& from) {
			std::ifstream in(from, std::ios::binary);
			const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
			out << text;
			if (!text.ends_with('\n')) out << '\n';
			return in.is_open() && !in.bad() && !text.empty();
		};
		if (!append(notices)) return std::format("'{}' cannot be read", edt::utf8_of(notices));
		out << "\n# Texts of the licences\n";
		for (const fs::path& text : licence_files(licenses)) {
			out << std::format("\n## licenses/{}\n\n```text\n", fs_paths::generic_utf8_of(text.lexically_relative(licenses)));
			if (!append(text)) return std::format("'{}' cannot be read", edt::utf8_of(text));
			out << "```\n";
		}
		out.close();
		return out ? std::string{} : std::format("'{}' cannot be written", edt::utf8_of(file));
	}

	// The mark goes last: what an interrupted removal leaves (a kill, a file another program holds) is still known as ours,
	// and the next run finishes it.
	std::error_code remove_staging(const fs::path& staging)
	{
		std::error_code ec;
		if (!fs::exists(staging, ec)) return {};
		std::vector<fs::path> entries;
		for (fs::directory_iterator it(staging, ec), end; !ec && it != end; it.increment(ec)) {
			if (it->path().filename() != fs::path(k_staging_mark)) entries.push_back(it->path());
		}
		if (ec) return ec;
		for (const fs::path& entry : entries) {
			fs::remove_all(entry, ec);
			if (ec) return ec;
		}
		fs::remove(staging / k_staging_mark, ec);
		if (ec) return ec;
		fs::remove(staging, ec);
		return ec;
	}

	// Removes the staging folder however the pass ends.
	struct staging_folder
	{
		fs::path path;
		~staging_folder()
		{
			static_cast<void>(remove_staging(path));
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

bool edt::is_cpp_runtime_file(std::string_view name)
{
	const std::string lower = lowered(std::string(name));
	constexpr std::string_view k_suffix = ".dll";
	if (!lower.ends_with(k_suffix)) return false;
	std::string_view rest = std::string_view(lower).substr(0, lower.size() - k_suffix.size());
	for (const std::string_view family : { "msvcp140", "vcruntime140", "concrt140" }) {
		if (!rest.starts_with(family)) continue;
		rest.remove_prefix(family.size());
		// msvcp140d, msvcp140d_atomic_wait, vcruntime140_1d.
		return rest.empty() || (rest.front() == '_' && rest.back() != 'd');
	}
	return false;
}

std::vector<fs::path> edt::cpp_runtime_files(const fs::path& bin)
{
	std::vector<fs::path> files{ bin / "msvcp140.dll", bin / "vcruntime140.dll", bin / "vcruntime140_1.dll" };
	const std::size_t always = files.size();
	std::error_code ec;
	for (fs::directory_iterator it(bin, ec), end; !ec && it != end; it.increment(ec)) {
		const std::string name = utf8_of(it->path().filename());
		const auto listed = [&](const fs::path& file) { return lowered(utf8_of(file.filename())) == lowered(name); };
		if (is_cpp_runtime_file(name) && std::ranges::none_of(files, listed)) files.push_back(it->path());
	}
	std::ranges::sort(files.begin() + static_cast<std::ptrdiff_t>(always), files.end());
	return files;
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

std::optional<platform::file_lock> edt::lock_packaging(const fs::path& root, std::string& why)
{
	std::string error;
	auto lock = platform::file_lock::try_acquire(root, fs::path(".snk") / "package.lock", &error);
	if (!lock) why = error.empty() ? "this project is being packaged already" : error;
	return lock;
}

namespace {
	bool names_preset(const boost::json::object& presets, std::string_view list, std::string_view name)
	{
		const boost::json::value* found = presets.if_contains(list);
		if (!found || !found->is_array()) return false;
		return std::ranges::any_of(found->get_array(), [name](const boost::json::value& preset) {
			const boost::json::value* own = preset.is_object() ? preset.get_object().if_contains("name") : nullptr;
			return own && own->is_string() && std::string_view(own->get_string()) == name;
		});
	}

	// Empty also for presets this cannot read in full (a broken file, "include"): CMake says what is wrong with those.
	std::string shipping_preset_problem(const fs::path& code_dir)
	{
		std::error_code ec;
		bool configure = false;
		bool build = false;
		for (const std::string_view name : { prj::k_cmake_presets_file_name, prj::k_cmake_user_presets_file_name }) {
			const fs::path file = code_dir / name;
			if (!fs::exists(file, ec)) continue;
			std::ifstream in(file, std::ios::binary);
			const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
			boost::system::error_code parse_ec;
			const boost::json::value doc = boost::json::parse(text, parse_ec);
			if (parse_ec || !doc.is_object() || doc.get_object().contains("include")) return {};
			configure = configure || names_preset(doc.get_object(), "configurePresets", "shipping");
			build = build || names_preset(doc.get_object(), "buildPresets", "shipping");
		}
		if (configure && build) return {};
		return "code/CMakePresets.json of the project has no 'shipping' configure and build preset, which Package Game builds "
			"the game with: add it and the if(SNK_SHIPPING) branch of code/CMakeLists.txt, as a new project of this editor has "
			"them (the guide \"package-game.md\", section on an older project)";
	}
}

std::string edt::package_refusal(const package_request& request, const std::function<bool(const fs::path& exe)>& is_running)
{
	std::error_code ec;
	const std::string platform = package_platform();
	if (!request.platforms.empty() && std::ranges::find(request.platforms, platform) == request.platforms.end()) {
		return std::format("\"platforms\" of project.snkproj does not name '{}'", platform);
	}
	if (request.runtime_modules.size() != 1) {
		return std::format("a packaged game has one runtime module compiled in; the project has {}", request.runtime_modules.size());
	}
	const std::string name = gck::package_file_name(request.project_name);
	if (reserved_name(name)) return std::format("the project's name '{}' cannot name a package", name);
	if (!fs::is_regular_file(request.sdk_dir / "snake_sdk_staticTargets.cmake", ec)) {
		return std::format("the SDK in '{}' has no static engine (snake_sdk_staticTargets.cmake)", utf8_of(request.sdk_dir));
	}
	if (std::string why = shipping_preset_problem(request.root / "code"); !why.empty()) return why;
	for (const fs::path& file : request.beside_exe) {
		if (fs::is_regular_file(file, ec)) continue;
		if (is_cpp_runtime_file(utf8_of(file.filename()))) {
			return std::format("'{}' is not there: a game needs the release C++ runtime beside it. An installed editor has it; a Debug "
				"build of the editor has only the debug one, which may not be given to players", utf8_of(file));
		}
		return std::format("'{}', which a package carries, is not there", utf8_of(file));
	}
	if (!fs::is_regular_file(request.notices, ec)) {
		return std::format("'{}', which a package carries, is not there", utf8_of(request.notices));
	}
	if (licence_files(request.licenses).empty()) {
		return std::format("'{}' holds no licence texts, which a package carries", utf8_of(request.licenses));
	}
	if (request.icon) {
		if (!fs::is_regular_file(*request.icon, ec)) return std::format("\"package.icon\": no file '{}'", utf8_of(*request.icon));
		const std::string bytes = read_start(*request.icon, k_max_icon_file + 1);
		if (!parse_icon(std::as_bytes(std::span(bytes)))) {
			return std::format("\"package.icon\": '{}' is not an .ico file this takes", utf8_of(*request.icon));
		}
	}
	if (!request.version.empty() && !prj::parse_game_version(request.version)) {
		return std::format("\"package.version\" is '{}', not {}", request.version, prj::k_game_version_form);
	}
	if (std::string why = gck::place_problem(request.output, request.content_roots, request.engine_resources); !why.empty()) {
		return why;
	}
	const fs::path staging = request.output / k_staging_name;
	if (fs::exists(staging, ec) && !fs::is_regular_file(staging / k_staging_mark, ec)
		&& !(fs::is_directory(staging, ec) && fs::is_empty(staging, ec))) {
		return std::format("'{}' is not a folder this made: it is left as it is", utf8_of(staging));
	}
	if (std::string why = foreign_report(request.output); !why.empty()) return why;
	const fs::path folder = request.output / named(name);
	if (fs::exists(folder, ec)) {
		if (is_running && is_running(folder / named(name + std::string(k_exe_suffix)))) {
			return "the packaged game is running: close it and package again";
		}
		if (!replaceable(folder, name)) {
			return std::format("'{}' holds something that is not an earlier package of this game: it is left as it is", utf8_of(folder));
		}
	}
	return {};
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
	if (std::string why = package_refusal(request, ports.is_running); !why.empty()) return fail(k_package_refused, std::move(why));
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
	// A run that ended between the two renames of the replacement left the package aside; one that ended while removing it,
	// some of its files.
	if (fs::exists(previous, ec)) {
		if (!fs::exists(folder, ec) || (fs::is_directory(folder, ec) && fs::is_empty(folder, ec))) {
			fs::remove(folder, ec);
			fs::rename(previous, folder, ec);
			if (ec) return fail(k_package_refused, std::format("'{}' cannot be put back: {}", utf8_of(previous), ec.message()));
		} else if (only_package_files(previous, name)) {
			fs::remove_all(previous, ec);
			if (ec) return fail(k_package_refused, std::format("'{}' cannot be removed: {}", utf8_of(previous), ec.message()));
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
	if (std::string why = folder_problem(); !why.empty()) return fail(k_package_refused, std::move(why));

	const fs::path staging_path = request.output / k_staging_name;
	ec = remove_staging(staging_path);
	if (ec) return fail(k_package_refused, std::format("'{}' cannot be emptied: {}", utf8_of(staging_path), ec.message()));
	fs::create_directories(staging_path, ec);
	if (ec) return fail(k_package_refused, std::format("'{}' cannot be made: {}", utf8_of(staging_path), ec.message()));
	write_text(staging_path / k_staging_mark, "");
	const staging_folder staging{ staging_path };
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
		const int code = gck::exit_code_of(*result.report);
		return fail(code != 0 ? code : k_package_data, std::format("the data has {} error(s): see '{}'", result.report->count(gck::severity::error),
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
	if (const std::string why = write_notices(request.notices, request.licenses, staged / fs::path(k_notices_name)); !why.empty()) {
		return fail(k_package_build, why);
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
	result.code = k_package_done;
	result.message = std::format("the game is packaged in '{}'", utf8_of(folder));
	fs::remove_all(previous, ec);
	if (ec) result.message += std::format("; the previous package was not removed from '{}': {}", utf8_of(previous), ec.message());
	return result;
}
