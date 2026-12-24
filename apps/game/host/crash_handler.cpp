#include "crash_handler.h"
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <system_error>
#include <thread>

#ifdef _WIN32
#include <crtdbg.h>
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
	char s_header[256] = {};
#ifdef _WIN32
	// Still open while the handlers may write to it: a filter running on another thread has read the old handle.
	native_file s_retired = k_no_file;
	LPTOP_LEVEL_EXCEPTION_FILTER s_previous_filter = nullptr;
	constexpr DWORD k_cpp_exception = 0xE06D7363;
	_invalid_parameter_handler s_previous_invalid_parameter = nullptr;
#endif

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

	// True once: the first one to die tells the run and writes its reason.
	bool claim_report()
	{
		if (s_reported.test_and_set()) return false;
		write_raw(s_header);
		return true;
	}

	void prepare_header(const char* program)
	{
#ifdef _WIN32
		const unsigned long process = GetCurrentProcessId();
#else
		const unsigned long process = static_cast<unsigned long>(::getpid());
#endif
		const std::time_t now = std::time(nullptr);
		std::tm utc{};
#ifdef _WIN32
		gmtime_s(&utc, &now);
#else
		gmtime_r(&now, &utc);
#endif
		char started[32] = {};
		std::strftime(started, sizeof(started), "%Y-%m-%d %H:%M:%S", &utc);
		std::snprintf(s_header, sizeof(s_header), "run: %.160s, process %lu, started %s UTC\n", program, process, started);
	}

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
		const DWORD code = info->ExceptionRecord->ExceptionCode;
		// The C runtime's filter turns a C++ exception into std::terminate, where what() is known.
		if (code == k_cpp_exception && s_previous_filter) return s_previous_filter(info);
		if (claim_report()) {
			char line[] = "crash: exception 0x00000000\n";
			constexpr std::size_t last_digit = sizeof(line) - 3;
			for (int digit = 0; digit < 8; ++digit) {
				line[last_digit - digit] = "0123456789abcdef"[(code >> (4 * digit)) & 0xF];
			}
			write_raw(line, sizeof(line) - 1);
		}
		return s_previous_filter ? s_previous_filter(info) : EXCEPTION_CONTINUE_SEARCH;
	}

	void on_abort(int)
	{
		if (claim_report()) write_raw("crash: abort\n");
	}

	// The CRT's own end for it fails fast past the filter and SIGABRT: without this crash.log would not name it.
	void on_invalid_parameter(const wchar_t* expression, const wchar_t* function, const wchar_t* file, unsigned int line,
		uintptr_t reserved)
	{
		if (claim_report()) write_raw("crash: invalid parameter of a C runtime function\n");
		_invoke_watson(expression, function, file, line, reserved);
	}

	// A window of the C runtime waits for a person, and the process has to end by itself. abort() keeps its fault
	// report, so the system's dump stays.
	void keep_the_runtime_without_windows()
	{
		_set_abort_behavior(0, _WRITE_ABORT_MSG);
		_set_error_mode(_OUT_TO_STDERR);
#ifdef _DEBUG
		for (const int report : { _CRT_ASSERT, _CRT_ERROR }) {
			_CrtSetReportMode(report, _CRTDBG_MODE_FILE | _CRTDBG_MODE_DEBUG);
			_CrtSetReportFile(report, _CRTDBG_FILE_STDERR);
		}
#endif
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
		if (claim_report()) write_raw(name_of(signal));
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
		if (claim_report()) {
			write_raw("crash: ");
			write_raw(reason);
			write_raw("\n");
		}
		log_and_flush_bounded(reason);
		std::abort();
	}
}

void snk::game_host::detail::install_crash_handler(const std::filesystem::path& file, const char* program)
{
	prepare_header(program);
	move_crash_file(file);
	s_previous_terminate = std::set_terminate(&on_terminate);
#ifdef _WIN32
	ULONG reserved = sizeof(char) * 64 * 1024;
	SetThreadStackGuarantee(&reserved);
	s_previous_filter = SetUnhandledExceptionFilter(&on_unhandled_exception);
	std::signal(SIGABRT, &on_abort);
	s_previous_invalid_parameter = _set_invalid_parameter_handler(&on_invalid_parameter);
	keep_the_runtime_without_windows();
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
#ifdef _WIN32
	close_file(s_retired);
	s_retired = s_file.exchange(opened);
#else
	// dup2 swaps the file under the descriptor the handler already holds.
	if (const native_file current = s_file.load(); current != k_no_file) {
		::dup2(opened, current);
		close_file(opened);
	} else {
		s_file = opened;
	}
#endif
	remove_if_empty(s_path);
	s_path = file;
}

void snk::game_host::detail::remove_crash_handler()
{
	std::set_terminate(s_previous_terminate);
#ifdef _WIN32
	SetUnhandledExceptionFilter(s_previous_filter);
	std::signal(SIGABRT, SIG_DFL);
	_set_invalid_parameter_handler(s_previous_invalid_parameter);
#else
	for (const int signal : k_signals) std::signal(signal, SIG_DFL);
	stack_t disabled{};
	disabled.ss_flags = SS_DISABLE;
	sigaltstack(&disabled, nullptr);
#endif
	close_file(s_file.exchange(k_no_file));
#ifdef _WIN32
	close_file(s_retired);
	s_retired = k_no_file;
#endif
	remove_if_empty(s_path);
	s_path.clear();
}
