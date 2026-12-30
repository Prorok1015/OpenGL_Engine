#include "shipping_session.h"
#include "crash_handler.h"
#include <snk/common/fs_paths.h>
#include <snk/common/snk_threads.h>
#include <snk/core/core_log_location.h>
#include <snk/project/prj_version.h>

#include <chrono>
#include <exception>
#include <filesystem>
#include <format>
#include <string>

#ifdef _WIN32
#include <windows.h>
#endif

namespace
{
	std::filesystem::path in_user_log_root(const char* name)
	{
		const std::filesystem::path root = core::user_log_root();
		return root.empty() ? std::filesystem::path{} : root / name;
	}

	std::string last_error_line()
	{
		engine::log_query errors;
		errors.min_level = engine::log_level::error;
		errors.limit = 1000;
		const engine::log_page page = engine::read_log_journal(errors);
		return page.entries.empty() ? std::string{} : page.entries.back().text;
	}

#ifdef _WIN32
	std::wstring wide(const std::string& text)
	{
		const int size = MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
		std::wstring out(static_cast<std::size_t>(size), L'\0');
		MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), size);
		return out;
	}
#endif
}

namespace snk::game_host::detail
{
	shipping_session::shipping_session(const host_options& options, bool headless, const char* program)
		: m_shipping(options.shipping), m_headless(headless), m_program(program)
	{}

	void shipping_session::game_started()
	{
		m_started = true;
	}

	engine::console_target shipping_session::console() const
	{
		if (m_headless) return engine::console_target::stderr_;
#ifdef __EMSCRIPTEN__
		// The console of the browser: a player does not see it, and it is all there is of a run somewhere else.
		return engine::console_target::stdout_;
#endif
		return m_shipping ? engine::console_target::none : engine::console_target::stdout_;
	}

	void shipping_session::start()
	{
		if (!m_shipping) return;
		// A thread of the logger does it.
		if constexpr (core::thread::available) engine::set_log_flush_interval(std::chrono::seconds(1));
		install_crash_handler(in_user_log_root("crash.log"), m_program, prj::to_string(prj::current_engine_version()).c_str());
	}

	void shipping_session::log_is_chosen(const std::string& project)
	{
		if (!m_shipping) return;
		set_crash_game(prj::to_string(prj::current_engine_version()).c_str(), project.c_str());
		const std::string log = engine::log_file_path();
		if (!log.empty()) move_crash_file(std::filesystem::path(log).parent_path() / "crash.log");
	}

	int shipping_session::finish(int exit_code) noexcept
	{
		if (!m_shipping) return exit_code;
		if (exit_code != 0 && !m_started) {
			// A path the code page cannot name, or no memory: the run still ends with its own code.
			try {
				tell_the_player(exit_code);
			} catch (const std::exception& e) {
				egLOG_ERROR("app", "the failed start could not be told: {}", e.what());
			}
		}
		remove_crash_handler();
		engine::set_log_flush_interval(std::chrono::seconds(0));
		return exit_code;
	}

	void shipping_session::tell_the_player(int exit_code)
	{
		std::string reason = last_error_line();
		if (reason.empty()) reason = std::format("exit code {}", exit_code);
		if (engine::log_file_path().empty()) {
			const std::filesystem::path file = in_user_log_root("startup.log");
			if (!file.empty()) engine::set_log_file(file.string());
		}
		engine::flush_log();
#ifdef _WIN32
		if (!m_headless) {
			// The log's path is in the code page the logger opens files with; the reason is UTF-8.
			const std::wstring text = L"The game could not run.\n\n" + wide(reason) + L"\n\nLog: "
				+ std::filesystem::path(engine::log_file_path()).wstring();
			MessageBoxW(nullptr, text.c_str(), L"Error", MB_OK | MB_ICONERROR);
		}
#endif
	}
}
