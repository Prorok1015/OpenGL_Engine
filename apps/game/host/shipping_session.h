#pragma once
#include <snk/common/logger/engine_log.h>
#include <snk/game_host/game_host.h>
#include <string>

// What a host with host_options::shipping does around the run (#594); without it every call does nothing but choose the
// console the host always had.
namespace snk::game_host::detail
{
	class shipping_session
	{
	public:
		shipping_session(const host_options& options, bool headless, const char* program);

		engine::console_target console() const;
		// The logger is up: flush it on a clock and watch for a crash.
		void start();
		// The services are up, so the log file the config names is open: crashes are written beside it and name the project.
		void log_is_chosen(const std::string& project);
		// The start level is up: a failure after this is not told in a window.
		void game_started();
		// Before the logger is shut down. A run that failed before the game started leaves a log file and, on Windows,
		// tells the player.
		int finish(int exit_code) noexcept;

	private:
		void tell_the_player(int exit_code);

		bool m_shipping;
		bool m_headless;
		const char* m_program;
		bool m_started = false;
	};
}
