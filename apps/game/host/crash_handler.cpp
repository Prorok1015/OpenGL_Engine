#include "crash_handler.h"
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <system_error>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace
{
#ifdef _WIN32
	using native_file = HANDLE;
	const native_file k_no_file = INVALID_HANDLE_VALUE;
#else
	using native_file = int;
	constexpr native_file k_no_file = -1;
	constexpr int k_signals[] = { SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGABRT };
	alignas(16) char s_signal_stack[64 * 1024];
#endif
	constexpr auto k_flush_limit = std::chrono::seconds(2);

	std::atomic<native_file> s_file{ k_no_file };
	std::atomic_flag s_reported = ATOMIC_FLAG_INIT;
	std::filesystem::path s_path;
	std::terminate_handler s_previous_terminate = nullptr;

	void write_raw(const char* text, std::size_t size)
	{
		const native_file file = s_file.load();
		if (file == k_no_file) return;
#ifdef _WIN32
		DWORD written = 0;
		WriteFile(file, text, static_cast<DWORD>(size), &written, nullptr);
#else
		while (size > 0) {
			const ssize_t written = ::write(file, text, size);
			if (written <= 0) return;
			text += written;
			size -= static_cast<std::size_t>(written);
		}
#endif
	}

	void write_raw(const char* text) { write_raw(text, std::strlen(text)); }

	native_file open_for_append(const std::filesystem::path& path)
	{
#ifdef _WIN32
		return CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
			OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
#else
		return ::open(path.c_str(), O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
#endif
	}

	void close_file(native_file file)
	{
		if (file == k_no_file) return;
#ifdef _WIN32
		CloseHandle(file);
#else
		::close(file);
#endif
	}

	void remove_if_empty(const std::filesystem::path& path)
	{
		std::error_code error;
		if (!path.empty() && std::filesystem::file_size(path, error) == 0 && !error) {
			std::filesystem::remove(path, error);
		}
	}

#ifdef _WIN32
	LONG WINAPI on_unhandled_exception(EXCEPTION_POINTERS* info)
	{
		if (!s_reported.test_and_set()) {
			static char line[64];
			const int size = std::snprintf(line, sizeof(line), "crash: exception 0x%08lx\n",
				static_cast<unsigned long>(info->ExceptionRecord->ExceptionCode));
			write_raw(line, static_cast<std::size_t>(size));
		}
		return EXCEPTION_CONTINUE_SEARCH;
	}

	void on_abort(int)
	{
		if (!s_reported.test_and_set()) write_raw("crash: abort\n");
	}
#else
	const char* name_of(int signal)
	{
		switch (signal) {
		case SIGSEGV: return "crash: SIGSEGV\n";
		case SIGBUS: return "crash: SIGBUS\n";
		case SIGFPE: return "crash: SIGFPE\n";
		case SIGILL: return "crash: SIGILL\n";
		default: return "crash: SIGABRT\n";
		}
	}

	// SA_RESETHAND has put the default action back: raised again, the signal ends the process as it would have.
	void on_signal(int signal)
	{
		if (!s_reported.test_and_set()) write_raw(name_of(signal));
		::raise(signal);
	}
#endif

	// Logging takes locks the dying thread may hold, so another thread does it and is not waited for without end.
	void log_and_flush_bounded(const char* reason)
	{
		static std::atomic<bool> done{ false };
		std::thread([reason] {
			egLOG_ERROR("app", "crash: {}", reason);
			engine::flush_log();
			done = true;
		}).detach();
		const auto deadline = std::chrono::steady_clock::now() + k_flush_limit;
		while (!done && std::chrono::steady_clock::now() < deadline) {
			std::this_thread::sleep_for(std::chrono::milliseconds(10));
		}
	}

	[[noreturn]] void on_terminate()
	{
		static char reason[512] = "std::terminate";
		if (const std::exception_ptr current = std::current_exception()) {
			try {
				std::rethrow_exception(current);
			} catch (const std::exception& e) {
				std::snprintf(reason, sizeof(reason), "std::terminate: %s", e.what());
			} catch (...) {
				std::snprintf(reason, sizeof(reason), "std::terminate: unknown exception");
			}
		}
		write_raw("crash: ");
		write_raw(reason);
		write_raw("\n");
		s_reported.test_and_set();
		log_and_flush_bounded(reason);
		std::abort();
	}
}

void snk::game_host::detail::install_crash_handler(const std::filesystem::path& file)
{
	move_crash_file(file);
	s_previous_terminate = std::set_terminate(&on_terminate);
#ifdef _WIN32
	ULONG reserved = sizeof(char) * 64 * 1024;
	SetThreadStackGuarantee(&reserved);
	SetUnhandledExceptionFilter(&on_unhandled_exception);
	std::signal(SIGABRT, &on_abort);
#else
	stack_t stack{};
	stack.ss_sp = s_signal_stack;
	stack.ss_size = sizeof(s_signal_stack);
	sigaltstack(&stack, nullptr);
	struct sigaction action{};
	action.sa_handler = &on_signal;
	action.sa_flags = SA_ONSTACK | SA_RESETHAND;
	sigemptyset(&action.sa_mask);
	for (const int signal : k_signals) sigaction(signal, &action, nullptr);
#endif
}

void snk::game_host::detail::move_crash_file(const std::filesystem::path& file)
{
	if (file.empty() || file == s_path) return;
	std::error_code error;
	std::filesystem::create_directories(file.parent_path(), error);
	const native_file opened = open_for_append(file);
	if (opened == k_no_file) {
		egLOG_WARN("app", "no crash log: '{}' cannot be opened", fs_paths::utf8_of(file));
		return;
	}
	close_file(s_file.exchange(opened));
	remove_if_empty(s_path);
	s_path = file;
}

void snk::game_host::detail::remove_crash_handler()
{
	std::set_terminate(s_previous_terminate);
#ifdef _WIN32
	SetUnhandledExceptionFilter(nullptr);
	std::signal(SIGABRT, SIG_DFL);
#else
	for (const int signal : k_signals) std::signal(signal, SIG_DFL);
	stack_t disabled{};
	disabled.ss_flags = SS_DISABLE;
	sigaltstack(&disabled, nullptr);
#endif
	close_file(s_file.exchange(k_no_file));
	remove_if_empty(s_path);
	s_path.clear();
}
