#include "edt_game_package_ports.h"
#include "edt_build_settings.h"
#include "edt_build_settings_model.h"
#include "edt_build_diagnostics.h"
#include "edt_exe_resources.h"
#include "edt_path_text.h"
#include "edt_sdk_configure.h"
#include "edt_tool_text.h"
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <snk/config/cfg_variables.h>
#include <snk/game_cook/gck_command.h>
#include <snk/platform/plt_process.h>
#include <snk/project/prj_json_text.h>
#include <boost/json.hpp>
#include <atomic>
#include <condition_variable>
#include <csignal>
#include <random>
#include <deque>
#include <format>
#include <fstream>
#include <future>
#include <mutex>
#include <system_error>
#include <thread>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
extern char** environ;
#endif

namespace fs = std::filesystem;
namespace json = boost::json;

namespace
{
	constexpr std::size_t k_tail_lines = 40;

	volatile std::sig_atomic_t g_interrupted = 0;

	extern "C" void on_interrupt(int)
	{
		g_interrupted = 1;
	}

	std::string joined(const std::deque<std::string>& lines)
	{
		std::string out;
		for (const std::string& line : lines) {
			out += '\n';
			out += line;
		}
		return out;
	}

	auto keep_tail(std::deque<std::string>& tail)
	{
		return [&tail](std::string_view line) {
			tail.emplace_back(line);
			if (tail.size() > k_tail_lines) tail.pop_front();
		};
	}

	// The environment of this process without the folder of the SDK: a player's machine has none.
	std::vector<std::string> player_environment()
	{
		std::vector<std::string> out;
		const auto keep = [&out](std::string entry) {
			std::string name = entry.substr(0, entry.find('='));
#ifdef _WIN32
			// Windows ignores the case of a variable's name.
			for (char& c : name) c = c >= 'a' && c <= 'z' ? static_cast<char>(c - 'a' + 'A') : c;
#endif
			if (name != "SNAKE_SDK_DIR") out.push_back(std::move(entry));
		};
#ifdef _WIN32
		if (wchar_t* block = GetEnvironmentStringsW()) {
			for (const wchar_t* at = block; *at != L'\0'; at += wcslen(at) + 1) {
				keep(fs_paths::utf8_of(fs::path(at)));
			}
			FreeEnvironmentStringsW(block);
		}
#else
		for (char** entry = environ; entry != nullptr && *entry != nullptr; ++entry) keep(*entry);
#endif
		return out;
	}

	bool running(const fs::path& exe)
	{
#ifdef _WIN32
		std::error_code ec;
		if (!fs::is_regular_file(exe, ec)) return false;
		// The image of a running program cannot be opened for writing.
		const HANDLE file = CreateFileW(exe.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
		if (file == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_SHARING_VIOLATION;
		CloseHandle(file);
#else
		// Replacing the files of a running game is harmless here.
		static_cast<void>(exe);
#endif
		return false;
	}
}

struct edt::interrupt_stop::state
{
	std::stop_source stop;
	void (*on_int)(int) = SIG_DFL;
	void (*on_term)(int) = SIG_DFL;
	std::jthread watch;
};

edt::interrupt_stop::interrupt_stop()
	: m_state(std::make_unique<state>())
{
	g_interrupted = 0;
	m_state->on_int = std::signal(SIGINT, on_interrupt);
	m_state->on_term = std::signal(SIGTERM, on_interrupt);
	m_state->watch = std::jthread([stop = m_state->stop](std::stop_token done) mutable {
		while (!done.stop_requested()) {
			if (g_interrupted != 0) {
				stop.request_stop();
				return;
			}
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
		}
	});
}

edt::interrupt_stop::~interrupt_stop()
{
	m_state->watch.request_stop();
	m_state->watch.join();
	std::signal(SIGINT, m_state->on_int);
	std::signal(SIGTERM, m_state->on_term);
}

std::stop_token edt::interrupt_stop::token() const
{
	return m_state->stop.get_token();
}

std::string edt::build_preset(const fs::path& root, const std::string& preset, const package_tools& tools, std::stop_token stop,
	std::vector<problem>* problems)
{
	const process_runner run = [](const fs::path& program, const std::vector<std::string>& args,
		const platform::process_options& options, const std::function<void(std::string_view)>& on_line, std::stop_token token) {
		return platform::run_process(program, args, options, on_line, token);
	};
	auto found = find_toolchain(tools.toolchain, run, stop);
	if (const std::string* why = std::get_if<std::string>(&found)) return *why;
	const toolchain& chain = std::get<toolchain>(found);

	std::error_code ec;
	const fs::path sdk = fs::absolute(tools.sdk_dir, ec);
	platform::process_options options;
	options.working_dir = root / "code";
	options.environment = chain.environment;
	set_variable(*options.environment, "SNAKE_SDK_DIR", utf8_of(sdk));
	const sdk_configure configure(root, preset, sdk);
	if (!configure.notice().empty()) egLOG_WARN("project/package", "{}", std::string_view(configure.notice()).substr(3));
	const std::vector<std::string> configure_args = configure.args();
	const std::vector<std::string> build{ "--build", "--preset", preset };
	for (const auto* args : { &configure_args, &build }) {
		std::deque<std::string> tail;
		build_output_parser parser;
		const auto outcome = run(chain.cmake, *args, options, [&parser, keep = keep_tail(tail)](std::string_view printed) {
			const std::string line = utf8_tool_line(printed);
			parser.feed(line);
			keep(line);
		}, stop);
		if (outcome.cancelled) return "cancelled";
		if (!outcome.error.empty() || outcome.exit_code != 0) {
			egLOG_WARN("project/package", "build of preset '{}' (last {} lines):{}", preset, tail.size(), joined(tail));
			if (problems) *problems = parser.take();
			return std::format("the preset '{}' did not build ({}): see the log", preset,
				outcome.error.empty() ? std::format("exit code {}", outcome.exit_code) : outcome.error);
		}
		if (args == &configure_args) configure.note_configured();
	}
	return {};
}

std::string edt::module_preset(const prj::project_context& project)
{
	const std::string configuration = load_build_settings(project.snk_dir()).configuration.value_or("debuggame");
	return preset_for_configuration(project.root / "code", configuration);
}

std::variant<fs::path, std::string> edt::build_shipping_host(const fs::path& root, const std::string& module,
	const package_tools& tools, std::stop_token stop, std::vector<problem>* problems)
{
	if (std::string why = build_preset(root, "shipping", tools, stop, problems); !why.empty()) return why;
	fs::path exe = root / "build" / "shipping" / fs_paths::path_from_utf8(module);
#ifdef _WIN32
	exe += ".exe";
#endif
	std::error_code ec;
	if (!fs::is_regular_file(exe, ec)) return std::format("the preset 'shipping' made no '{}'", utf8_of(exe));
	return exe;
}

std::variant<edt::package_request, std::string> edt::make_package_request(const prj::project_context& project,
	const fs::path& engine_resources, const fs::path& sdk_dir, fs::path output)
{
	package_request out;
	out.root = project.root;
	out.project_name = project.data.name;
	out.platforms = project.data.platforms;
	for (const auto& module : project.data.modules) {
		if (module.kind == prj::module_kind::runtime) out.runtime_modules.push_back(module.name);
	}
	std::error_code ec;
	out.output = fs::absolute(output.empty() ? project.root / "build" / "package" : std::move(output), ec).lexically_normal();
	out.content_roots = project.content_roots;
	out.engine_resources = engine_resources;
	out.sdk_dir = sdk_dir;

	const fs::path program = platform::current_executable();
	const fs::path bin = program.parent_path();
#ifdef _WIN32
	out.beside_exe = cpp_runtime_files(bin);
#endif
	out.notices = (bin / ".." / "THIRD_PARTY_NOTICES.md").lexically_normal();
	out.licenses = (bin / ".." / "licenses").lexically_normal();

	const auto manifest = prj::read_project_file(project.root, project.manifest_file.filename());
	boost::system::error_code parse_ec;
	const json::value document = json::parse(manifest.text, parse_ec);
	const json::object* root = parse_ec ? nullptr : document.if_object();
	if (!root) return std::string("project.snkproj cannot be read");
	if (const json::value* package = root->if_contains("package")) {
		if (!package->is_object()) return std::string("\"package\" of project.snkproj is not an object");
		const auto text = [&](const char* key) -> std::optional<std::string> {
			const json::value* value = package->as_object().if_contains(key);
			if (!value) return std::string{};
			if (!value->is_string()) return std::nullopt;
			return std::string(value->as_string());
		};
		const auto icon = text("icon");
		const auto version = text("version");
		if (!icon || !version) return std::string("\"package.icon\" and \"package.version\" are strings");
		if (!icon->empty()) out.icon = project.root / fs_paths::path_from_utf8(*icon);
		out.version = *version;
	}
	return out;
}

std::string edt::trial_run_game(const fs::path& exe, std::stop_token stop, std::chrono::seconds limit)
{
	std::error_code ec;
	const fs::path user = fs::temp_directory_path(ec) / std::format("snk_trial_user_{:08x}", std::random_device{}());
	fs::create_directories(user, ec);

	// Stops the run for the caller's cancel and for the limit; run_process ends the whole process tree.
	std::stop_source ended;
	const std::stop_callback cancel(stop, [ended]() mutable { ended.request_stop(); });
	std::atomic<bool> timed_out = false;
	std::jthread watchdog([&](std::stop_token done) {
		std::mutex mutex;
		std::condition_variable_any wake;
		std::unique_lock lock(mutex);
		if (!wake.wait_for(lock, done, limit, [] { return false; }) && !done.stop_requested()) {
			timed_out = true;
			ended.request_stop();
		}
	});

	platform::process_options options;
	options.working_dir = exe.parent_path();
	options.environment = player_environment();
	std::deque<std::string> tail;
	const auto outcome = platform::run_process(exe, { "--headless", "--set", "game/exit_after_level_loaded", "true",
		"resource/user_path", utf8_of(user) }, options, keep_tail(tail), ended.get_token());
	watchdog.request_stop();
	watchdog.join();
	fs::remove_all(user, ec);

	if (stop.stop_requested()) return "cancelled";
	if (timed_out) {
		return std::format("the packaged game did not load its start level within {} s:{}", limit.count(), joined(tail));
	}
	if (!outcome.error.empty()) return std::format("the packaged game did not start: {}", outcome.error);
	if (outcome.exit_code != 0) return std::format("the packaged game exited with {}:{}", outcome.exit_code, joined(tail));
	return {};
}

std::function<bool(const std::function<void()>& fn)> edt::main_thread_hops(
	std::function<void(std::function<void()>)> post_main, std::stop_token stop)
{
	return [post_main = std::move(post_main), stop = std::move(stop)](const std::function<void()>& fn) {
		struct hop
		{
			// By the main thread before it runs `fn`, or by the waiter that gives up: `fn` lives only while it waits.
			std::atomic_flag claimed;
			std::promise<void> done;
		};
		const auto item = std::make_shared<hop>();
		std::future<void> ran = item->done.get_future();
		post_main([item, work = &fn] {
			if (item->claimed.test_and_set()) return;
			try {
				(*work)();
				item->done.set_value();
			} catch (...) {
				item->done.set_exception(std::current_exception());
			}
		});
		while (ran.wait_for(std::chrono::milliseconds(50)) != std::future_status::ready) {
			if (stop.stop_requested() && !item->claimed.test_and_set()) return false;
		}
		ran.get();
		return true;
	};
}

edt::package_ports edt::make_package_ports(const package_request& request, const package_tools& tools)
{
	package_ports out;
	out.build_host = [root = request.root, modules = request.runtime_modules, tools](std::stop_token stop) {
		return build_shipping_host(root, modules.front(), tools, stop);
	};
#ifdef _WIN32
	out.stamp = [](const fs::path& exe, const package_request& of) {
		const exe_version version = prj::parse_game_version(of.version.empty() ? "0.0.0" : of.version).value_or(exe_version{});
		return stamp_executable(exe, of.icon, version, exe.stem().u16string());
	};
#endif
	out.trial_run = [](const fs::path& exe, std::stop_token stop) { return trial_run_game(exe, stop); };
	out.is_running = running;
	out.on_stage = [](package_stage stage) {
		constexpr const char* k_names[] = { "building the game module", "building the game", "cooking the resources",
			"putting the package together", "trying the packaged game", "replacing the previous package" };
		egLOG_INFO("project/package", "{}", k_names[static_cast<int>(stage)]);
	};
	return out;
}
