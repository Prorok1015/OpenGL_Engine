// Temporary (#1867): what the handlers installed on the main thread see of an exception on another thread.
#define NOMINMAX
#include <windows.h>
#include <dbghelp.h>
#include <process.h>
#include <crtdbg.h>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <new>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>
#pragma comment(lib, "dbghelp.lib")
extern "C" __declspec(dllimport) void throw_in_dll();

struct seen { DWORD code = 0; void* object = nullptr; void* stack[48] = {}; int depth = 0; };
thread_local seen t_seen;
LPTOP_LEVEL_EXCEPTION_FILTER g_previous = nullptr;
bool g_veh = false, g_fault_in_handler = false;

void out(const char* text) { DWORD n; WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, (DWORD)std::strlen(text), &n, nullptr); }

void stack_line(const char* label, void* const* frames, int depth)
{
	char line[1600]; int at = std::snprintf(line, sizeof line, "    %s:", label);
	HANDLE process = GetCurrentProcess();
	alignas(SYMBOL_INFO) char memory[sizeof(SYMBOL_INFO) + 256];
	for (int i = 0; i < depth && at < 1400; ++i) {
		auto* symbol = reinterpret_cast<SYMBOL_INFO*>(memory); symbol->SizeOfStruct = sizeof(SYMBOL_INFO); symbol->MaxNameLen = 200;
		DWORD64 off = 0;
		at += std::snprintf(line + at, sizeof line - at, " %.60s", SymFromAddr(process, (DWORD64)frames[i], &off, symbol) ? symbol->Name : "?");
	}
	std::snprintf(line + at, sizeof line - at, "\n"); out(line);
}

using query_fn = LONG(NTAPI*)(HANDLE, int, void*, ULONG, ULONG*);
query_fn g_query = nullptr;

void report(const char* who)
{
	char line[512];
	struct { USHORT length, maximum; wchar_t* buffer; wchar_t text[64]; } name{};
	ULONG got = 0; const LONG status = g_query(GetCurrentThread(), 38, &name, sizeof name, &got);
	std::snprintf(line, sizeof line, "  %s: thread %lu name(status %08lx) '%.*ls' uncaught=%d\n", who, GetCurrentThreadId(), (unsigned long)status,
		status == 0 ? name.length / 2 : 0, name.buffer ? name.buffer : L"", std::uncaught_exceptions());
	out(line);
	const std::exception_ptr now = std::current_exception();
	if (!now) out("    current_exception: none\n");
	else try { std::rethrow_exception(now); }
	catch (const std::exception& e) { std::snprintf(line, sizeof line, "    current_exception: %s\n", e.what()); out(line); }
	catch (...) { out("    current_exception: unknown type\n"); }
	void* frames[48]; const int depth = CaptureStackBackTrace(0, 48, frames, nullptr);
	stack_line("stack here", frames, depth);
	if (g_veh) { std::snprintf(line, sizeof line, "    veh on this thread: code %08lx\n", t_seen.code); out(line); stack_line("stack at throw", t_seen.stack, t_seen.depth); }
}

LONG CALLBACK on_vectored(EXCEPTION_POINTERS* info)
{
	const DWORD code = info->ExceptionRecord->ExceptionCode;
	if (code == 0xE06D7363 && info->ExceptionRecord->ExceptionInformation[1] == 0) return EXCEPTION_CONTINUE_SEARCH; // rethrow
	t_seen.code = code; t_seen.object = (void*)info->ExceptionRecord->ExceptionInformation[1];
	t_seen.depth = CaptureStackBackTrace(0, 48, t_seen.stack, nullptr);
	return EXCEPTION_CONTINUE_SEARCH;
}
LONG WINAPI on_filter(EXCEPTION_POINTERS* info)
{
	char line[96]; std::snprintf(line, sizeof line, "  [filter] code %08lx\n", info->ExceptionRecord->ExceptionCode); out(line);
	report("filter");
	if (g_fault_in_handler) *(volatile int*)8 = 1;
	return g_previous ? g_previous(info) : EXCEPTION_CONTINUE_SEARCH;
}
void on_abort(int) { report("SIGABRT"); if (g_fault_in_handler) *(volatile int*)8 = 1; }
[[noreturn]] void on_terminate() { report("terminate handler"); std::abort(); }

__declspec(noinline) void throw_it() { throw std::runtime_error("thrown text"); }
__declspec(noinline) void in_noexcept() noexcept { throw_it(); }
#pragma warning(disable : 4717)
__declspec(noinline) int overflow(int n) { volatile char big[4096]; big[n % 4096] = 1; return overflow(n + 1) + big[0]; }

void named(void (*body)()) { SetThreadDescription(GetCurrentThread(), L"snk-probe-1"); body(); }
void (*g_body)() = nullptr;
DWORD WINAPI raw_thread(void*) { named(g_body); return 0; }
unsigned __stdcall crt_thread(void*) { named(g_body); return 0; }

int child(const std::string& how)
{
	_set_abort_behavior(0, _WRITE_ABORT_MSG); _set_error_mode(_OUT_TO_STDERR); SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
	SymSetOptions(SYMOPT_UNDNAME); SymInitialize(GetCurrentProcess(), nullptr, TRUE);
	g_query = (query_fn)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryInformationThread");
	std::set_terminate(&on_terminate);
	g_previous = SetUnhandledExceptionFilter(&on_filter);
	std::signal(SIGABRT, &on_abort);
	g_veh = how.find("+veh") != std::string::npos; g_fault_in_handler = how.find("+fault") != std::string::npos;
	if (g_veh) AddVectoredExceptionHandler(1, &on_vectored);
	const std::string what = how.substr(0, how.find('+'));
	g_body = &throw_it;
	if (what == "main") throw_it();
	if (what == "main_noexcept") in_noexcept();
	if (what == "int") g_body = [] { throw 5; };
	if (what == "dll") g_body = [] { throw_in_dll(); };
	if (what == "noexcept") g_body = &in_noexcept;
	if (what == "rethrow") g_body = [] { try { throw_it(); } catch (...) { throw; } };
	if (what == "caught_then_abort") g_body = [] { try { throw_it(); } catch (...) {} std::abort(); };
	if (what == "in_catch_abort") g_body = [] { try { throw_it(); } catch (...) { std::abort(); } };
	if (what == "terminate") g_body = [] { std::terminate(); };
	if (what == "segv") g_body = [] { *(volatile int*)8 = 1; };
	if (what == "overflow") g_body = [] { overflow(1); };
	if (what == "heap") g_body = [] { char* p = (char*)std::malloc(64); std::memset(p - 16, 0x41, 128); std::free(p); std::free(std::malloc(64)); };
	if (what == "joinable") { std::thread t([] { Sleep(100000); }); return 0; }
	if (what == "raw") { WaitForSingleObject(CreateThread(nullptr, 0, &raw_thread, nullptr, 0, nullptr), INFINITE); return 0; }
	if (what == "crt") { WaitForSingleObject((HANDLE)_beginthreadex(nullptr, 0, &crt_thread, nullptr, 0, nullptr), INFINITE); return 0; }
	if (what == "jthread") { std::jthread t([] { named(g_body); }); t.join(); return 0; }
	if (what == "set_in_thread") { std::thread t([] { std::set_terminate(&on_terminate); named(g_body); }); t.join(); return 0; }
	std::thread t([] { named(g_body); }); t.join();
	return 0;
}

int main(int argc, char** argv)
{
	if (argc > 1) return child(argv[1]);
	for (const char* how : { "main", "main_noexcept", "thread", "thread+veh", "jthread", "raw", "raw+veh", "crt", "noexcept", "dll", "dll+veh", "int", "int+veh", "rethrow", "rethrow+veh",
			"set_in_thread", "joinable", "terminate", "caught_then_abort+veh", "in_catch_abort", "segv", "segv+veh", "overflow", "heap", "heap+veh", "thread+fault", "raw+fault" }) {
		std::string head = std::string("\n### ") + how + "\n"; out(head.c_str());
		wchar_t exe[MAX_PATH]; GetModuleFileNameW(nullptr, exe, MAX_PATH);
		std::wstring line = L"\"" + std::wstring(exe) + L"\" " + std::wstring(how, how + std::strlen(how));
		STARTUPINFOW si{}; si.cb = sizeof si; PROCESS_INFORMATION pi{};
		CreateProcessW(nullptr, line.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &si, &pi);
		const DWORD waited = WaitForSingleObject(pi.hProcess, 20000); if (waited != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 99);
		WaitForSingleObject(pi.hProcess, 5000);
		DWORD code = 0; GetExitCodeProcess(pi.hProcess, &code);
		std::string tail = "  exit " + std::to_string(code) + (waited ? " HUNG" : "") + "\n"; char hex[32]; std::snprintf(hex, sizeof hex, "  = 0x%08lx\n", code); out(tail.c_str()); out(hex);
	}
	const auto cost = [] { const auto from = std::chrono::steady_clock::now(); for (int i = 0; i < 20000; ++i) try { throw_it(); } catch (...) {} return std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - from).count() / 20000; };
	const double plain = cost(); AddVectoredExceptionHandler(1, &on_vectored); const double watched = cost();
	char line[128]; std::snprintf(line, sizeof line, "\ncaught throw: %.2f us, with the vectored handler %.2f us\n", plain, watched); out(line);
}
