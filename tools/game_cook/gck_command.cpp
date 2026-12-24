#include <snk/game_cook/gck_command.h>
#include "gck_outdated.h"
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <snk/platform/plt_windows_names.h>
#include <snk/project/prj_json_text.h>
#include <snk/project/prj_project.h>
#include <snk/resource/res_pack.h>
#include <algorithm>
#include <format>
#include <optional>
#include <system_error>
#include <utility>

namespace fs = std::filesystem;

namespace
{
	constexpr std::string_view k_refused_characters = "<>:\"/\\|?*";
	constexpr std::string_view k_default_name = "game";
	constexpr std::size_t k_max_name_bytes = 100;

	void print_to_log(gck::severity level, std::string_view text)
	{
		if (level == gck::severity::error) {
			egLOG_ERROR("project/package", "{}", text);
		} else {
			egLOG_WARN("project/package", "{}", text);
		}
	}
}

std::string gck::package_file_name(std::string_view name)
{
	std::string out;
	for (const char c : name) {
		const bool refused = static_cast<unsigned char>(c) < 0x20 || c == 0x7F || k_refused_characters.find(c) != std::string_view::npos;
		out += refused ? '_' : c;
	}
	if (out.size() > k_max_name_bytes) {
		std::size_t end = k_max_name_bytes;
		while (end > 0 && (static_cast<unsigned char>(out[end]) & 0xC0) == 0x80) --end; // not inside a UTF-8 character
		out.resize(end);
	}
	while (!out.empty() && (out.back() == '.' || out.back() == ' ')) out.pop_back();
	while (!out.empty() && (out.front() == '.' || out.front() == ' ')) out.erase(out.begin());
	if (out.empty()) return std::string{ k_default_name };
	if (platform::beneath::windows_refuses_name(fs_paths::path_from_utf8(out).u16string())) out.insert(out.begin(), '_');
	return out;
}

int gck::exit_code_of(const cook_report& report)
{
	if (report.status == cook_status::ok) return k_exit_done;
	const bool refused = report.status == cook_status::cancelled
		|| std::ranges::any_of(report.problems, [](const problem& found) { return found.kind == problem_kind::project; });
	return refused ? k_exit_refused : k_exit_data;
}

int gck::run_cook(const cook_command& command, const cook_context& context, const std::function<void(severity, std::string_view)>& print)
{
	const auto say = [&print](severity level, std::string_view text) { print ? print(level, text) : print_to_log(level, text); };
	const fs::path folder = command.output.empty() ? command.project / "build" / "package" : command.output;
	const prj::open_result project = prj::open_project(command.project);
	if (!project.context) {
		say(severity::error, project.error);
		return k_exit_refused;
	}
	std::string why = place_problem(folder, project.context->content_roots, command.engine_resources);
	if (why.empty()) why = built_modules_problem(folder, *project.context);
	if (!why.empty()) {
		say(severity::error, why);
		return k_exit_refused;
	}
	std::error_code ec;
	fs::create_directories(folder, ec);
	if (ec) {
		say(severity::error, std::format("cannot create '{}': {}", fs_paths::utf8_of(folder), ec.message()));
		return k_exit_refused;
	}

	cook_request request;
	request.project = command.project;
	request.engine_resources = command.engine_resources;
	request.output = folder / fs_paths::path_from_utf8(package_file_name(command.project_name) + std::string{ res::k_pack_extension });
	request.declared = command.declared;
	request.allow_outdated = command.allow_outdated;
	const cook_report report = cook_project(request, context);

	for (const problem& found : report.problems) say(found.level, to_text(found));
	for (const auto& [name, text] : { std::pair{ "report.json", report_json(report) }, std::pair{ "report.md", report_markdown(report) } }) {
		if (const std::optional<std::string> error = prj::write_text_atomically(folder / name, text)) {
			say(severity::error, std::format("cannot write the {}: {}", name, *error));
			return k_exit_data;
		}
	}
	if (report.status == cook_status::ok) {
		egLOG_INFO("project/package", "cooked {} files into '{}' ({} bytes); {} files of the project are not in it, see report.md",
			report.files.size(), fs_paths::utf8_of(request.output), report.pack_size, report.unreached.size());
	} else {
		say(severity::error, std::format("no pack was written: {} error(s), see '{}'", report.count(severity::error),
			fs_paths::utf8_of(folder / "report.md")));
	}
	return exit_code_of(report);
}
