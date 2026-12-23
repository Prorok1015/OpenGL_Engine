#include "shipping_session.h"
#include "crash_handler.h"
#include <snk/common/fs_paths.h>
#include <snk/core/core_log_location.h>

#include <chrono>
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
	shipping_session::shipping_session(const host_options& options, bool headless)
		: m_shipping(options.shipping), m_headless(headless)
	{}

	engine::console_target shipping_session::console() const
	{
		if (m_headless) return engine::console_target::stderr_;
		return m_shipping ? engine::console_target::none : engine::console_target::stdout_;
	}

	void shipping_session::start()
	{
		if (!m_shipping) return;
		engine::set_log_flush_interval(std::chrono::seconds(1));
		install_crash_handler(in_user_log_root("crash.log"));
	}

	void shipping_session::log_is_chosen()
	{
		if (!m_shipping) return;
		const std::string log = engine::log_file_path();
		if (!log.empty()) move_crash_file(std::filesystem::path(log).parent_path() / "crash.log");
	}

	int shipping_session::finish(int exit_code)
	{
		if (!m_shipping) return exit_code;
		if (exit_code != 0) tell_the_player(exit_code);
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
			const std::string text = std::format("The game could not run.\n\n{}\n\nLog: {}", reason, engine::log_file_path());
			MessageBoxW(nullptr, wide(text).c_str(), L"Error", MB_OK | MB_ICONERROR);
		}
#endif
	}
}
