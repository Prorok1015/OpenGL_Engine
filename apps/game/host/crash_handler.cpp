#include "crash_handler.h"
#include "crash_report.h"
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
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <fcntl.h>
#include <pthread.h>
#include <sys/syscall.h>
#include <time.h>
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
	// For the whole report: after it the process ends with what is written. A handler may wait for a lock (the heap's, the
	// loader's) that a stopped thread holds, and a game that hangs after its crash is worse than a short report.
	constexpr unsigned k_report_seconds = 8;

	std::atomic<native_file> s_file{ k_no_file };
	std::atomic_flag s_reported = ATOMIC_FLAG_INIT;
	std::filesystem::path s_path;
	std::terminate_handler s_previous_terminate = nullptr;
	char s_header[256] = {};
	// Two texts, so a crash during set_crash_game reads a whole one.
	char s_game[2][256] = {};
	std::atomic<const char*> s_game_line{ s_game[0] };
	std::atomic<unsigned long> s_dying_thread{ 0 };
	std::atomic<bool> s_reason_written{ false };
	std::atomic<bool> s_report_done{ false };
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

	unsigned long this_thread()
	{
#ifdef _WIN32
		return GetCurrentThreadId();
#else
		return static_cast<unsigned long>(::syscall(SYS_gettid));
#endif
	}

	void write_reason(const char* reason)
	{
		if (s_reason_written.exchange(true)) return;
		write_raw("crash: ");
		write_raw(reason);
		write_raw("\n");
	}

#ifdef _WIN32
	HANDLE s_report_begins = nullptr;
	HANDLE s_report_ends = nullptr;
	HANDLE s_watchdog = nullptr;
	// What the process ends with when its report hangs: the code it would have ended with.
	std::atomic<DWORD> s_exit_code{ 0 };

	DWORD WINAPI watch_the_report(void*)
	{
		const HANDLE either[] = { s_report_ends, s_report_begins };
		if (WaitForMultipleObjects(2, either, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) return 0;
		if (WaitForSingleObject(s_report_ends, k_report_seconds * 1000) != WAIT_TIMEOUT || IsDebuggerPresent()) return 0;
		write_reason("the report hung before it knew the reason");
		TerminateProcess(GetCurrentProcess(), s_exit_code);
		return 0;
	}

	void watch(DWORD exit_code)
	{
		s_exit_code = exit_code;
		if (s_report_begins) SetEvent(s_report_begins);
	}

	void stop_watching()
	{
		if (s_report_ends) SetEvent(s_report_ends);
	}

	// abort() ends a Debug process with 3, a Release one with the fail fast code of its fault report.
#ifdef _DEBUG
	constexpr DWORD k_abort_code = 3;
#else
	constexpr DWORD k_abort_code = 0xC0000409;
#endif
#else
	std::atomic<int> s_dying_signal{ SIGABRT };

	void on_alarm(int)
	{
		write_reason("the report hung before it knew the reason");
		const int signal = s_dying_signal;
		std::signal(signal, SIG_DFL);
		sigset_t set;
		sigemptyset(&set);
		sigaddset(&set, signal);
		pthread_sigmask(SIG_UNBLOCK, &set, nullptr);
		::kill(::getpid(), signal);
	}

	void watch(int signal)
	{
		s_dying_signal = signal;
		std::signal(SIGALRM, &on_alarm);
		::alarm(k_report_seconds);
	}

	void stop_watching() { ::alarm(0); }
#endif

	void pause_briefly()
	{
#ifdef _WIN32
		Sleep(10);
#else
		const timespec pause{ 0, 10'000'000 };
		::nanosleep(&pause, nullptr);
#endif
	}

	// True for the first thread to die: it reports. One that dies meanwhile waits, or its end would cut the report short.
	// False again for the first one when its report broke: what is known is written, the process goes on to its end.
	template<typename Code>
	bool claim_report(Code code)
	{
		if (s_reported.test_and_set()) {
			if (s_dying_thread == this_thread()) {
				write_reason("the report broke before it knew the reason");
			} else {
				for (unsigned i = 0; i < k_report_seconds * 100 && !s_report_done; ++i) pause_briefly();
			}
			return false;
		}
		s_dying_thread = this_thread();
		watch(code);
		write_raw(s_header);
		write_raw(s_game_line);
		return true;
	}

	// The reason first where it is known without asking the heap.
	void write_report(const char* reason)
	{
		write_reason(reason);
		snk::game_host::detail::write_crash_thread(&write_raw);
		snk::game_host::detail::write_crash_stack(&write_raw);
	}

	// The process is about to end by itself.
	void finish_report()
	{
		s_report_done = true;
		stop_watching();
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
		if (claim_report(code)) {
			char reason[] = "exception 0x00000000";
			constexpr std::size_t last_digit = sizeof(reason) - 2;
			for (int digit = 0; digit < 8; ++digit) {
				reason[last_digit - digit] = "0123456789abcdef"[(code >> (4 * digit)) & 0xF];
			}
			write_report(reason);
			finish_report();
		}
		return s_previous_filter ? s_previous_filter(info) : EXCEPTION_CONTINUE_SEARCH;
	}

	// The CRT's own end for it fails fast past the filter and SIGABRT: without this crash.log would not name it.
	void on_invalid_parameter(const wchar_t* expression, const wchar_t* function, const wchar_t* file, unsigned int line,
		uintptr_t reserved)
	{
		if (claim_report(DWORD{ 0xC0000417 })) {
			write_report("invalid parameter of a C runtime function");
			finish_report();
		}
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
		case SIGSEGV: return "SIGSEGV";
		case SIGBUS: return "SIGBUS";
		case SIGFPE: return "SIGFPE";
		case SIGILL: return "SIGILL";
		default: return "SIGABRT";
		}
	}

	// SA_RESETHAND has put the default action back: raised again, the signal ends the process as it would have.
	void on_signal(int signal)
	{
		if (claim_report(signal)) {
			write_report(name_of(signal));
			finish_report();
		}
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

	// The text of the exception in flight, on one line and cut to `size`; `plain` without one. It asks the heap (MSVC copies the
	// exception), so it is the last thing a report does.
	void describe_exception(char* out, std::size_t size, const char* plain, const char* prefix)
	{
		std::snprintf(out, size, "%s", plain);
		const std::exception_ptr current = std::current_exception();
		if (!current) return;
		try {
			std::rethrow_exception(current);
		} catch (const std::exception& e) {
			std::snprintf(out, size, "%s: %s", prefix, e.what());
		} catch (...) {
			std::snprintf(out, size, "%s: unknown exception", prefix);
		}
		for (char* c = out; *c != '\0'; ++c) {
			if (static_cast<unsigned char>(*c) < ' ') *c = ' ';
		}
	}

	void report_exception(const char* plain, const char* prefix)
	{
		static char reason[512];
		snk::game_host::detail::write_crash_thread(&write_raw);
		snk::game_host::detail::write_crash_stack(&write_raw);
		describe_exception(reason, sizeof(reason), plain, prefix);
		write_reason(reason);
		log_and_flush_bounded(reason);
		finish_report();
	}

	[[noreturn]] void on_terminate()
	{
#ifdef _WIN32
		const bool first = claim_report(k_abort_code);
#else
		const bool first = claim_report(SIGABRT);
#endif
		if (first) report_exception("std::terminate", "std::terminate");
		std::abort();
	}

#ifdef _WIN32
	// MSVC keeps a terminate handler for each thread, so an exception nobody catches on another one comes here alone (#1867):
	// on the thread that threw and before its stack is unwound.
	void on_abort(int)
	{
		if (claim_report(k_abort_code)) report_exception("abort", "abort, uncaught exception");
	}
#endif
}

void snk::game_host::detail::install_crash_handler(const std::filesystem::path& file, const char* program, const char* engine)
{
	prepare_header(program);
	set_crash_game(engine, "");
	prepare_crash_report();
	move_crash_file(file);
	s_previous_terminate = std::set_terminate(&on_terminate);
#ifdef _WIN32
	ULONG reserved = sizeof(char) * 64 * 1024;
	SetThreadStackGuarantee(&reserved);
	s_previous_filter = SetUnhandledExceptionFilter(&on_unhandled_exception);
	std::signal(SIGABRT, &on_abort);
	s_previous_invalid_parameter = _set_invalid_parameter_handler(&on_invalid_parameter);
	keep_the_runtime_without_windows();
	s_report_begins = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	s_report_ends = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	if (s_report_begins && s_report_ends) {
		s_watchdog = CreateThread(nullptr, 64 * 1024, &watch_the_report, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
	}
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

void snk::game_host::detail::set_crash_game(const char* engine, const char* project)
{
	char* const next = s_game_line == s_game[0] ? s_game[1] : s_game[0];
	std::snprintf(next, sizeof(s_game[0]), "game: '%.120s', engine %.60s\n", project, engine);
	s_game_line = next;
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
	if (s_watchdog) {
		SetEvent(s_report_ends);
		WaitForSingleObject(s_watchdog, INFINITE);
		CloseHandle(s_watchdog);
		s_watchdog = nullptr;
	}
	for (HANDLE* const event : { &s_report_begins, &s_report_ends }) {
		if (*event) CloseHandle(*event);
		*event = nullptr;
	}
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
