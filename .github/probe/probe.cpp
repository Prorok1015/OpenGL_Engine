// Temporary (#2113): what a half-made or damaged AppContainer profile lacks, and how a start in it fails.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <sddl.h>
#include <userenv.h>
#include <objbase.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>
namespace fs = std::filesystem;
using clk = std::chrono::steady_clock;

std::wstring sid_text(PSID sid) { LPWSTR t = nullptr; ConvertSidToStringSidW(sid, &t); std::wstring s = t ? t : L""; LocalFree(t); return s; }
std::wstring local() { wchar_t b[MAX_PATH]; GetEnvironmentVariableW(L"LOCALAPPDATA", b, MAX_PATH); return b; }
const wchar_t* k_mappings = L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppContainer\\Mappings\\";
const wchar_t* k_storage = L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\CurrentVersion\\AppContainer\\Storage\\";
bool key(const std::wstring& path) { HKEY k; const bool there = RegOpenKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, KEY_READ, &k) == 0; if (there) RegCloseKey(k); return there; }

DWORD start(PSID sid)
{
	SECURITY_CAPABILITIES caps{}; caps.AppContainerSid = sid;
	SIZE_T size = 0; InitializeProcThreadAttributeList(nullptr, 1, 0, &size);
	std::vector<char> mem(size); auto* list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(mem.data());
	InitializeProcThreadAttributeList(list, 1, 0, &size);
	UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_SECURITY_CAPABILITIES, &caps, sizeof(caps), nullptr, nullptr);
	STARTUPINFOEXW si{}; si.StartupInfo.cb = sizeof(si); si.lpAttributeList = list;
	PROCESS_INFORMATION pi{};
	wchar_t cmd[] = L"C:\\Windows\\System32\\whoami.exe";
	const BOOL ok = CreateProcessW(cmd, cmd, nullptr, nullptr, FALSE, DETACHED_PROCESS | EXTENDED_STARTUPINFO_PRESENT, nullptr, L"C:\\Windows\\System32", &si.StartupInfo, &pi);
	const DWORD error = ok ? 0 : GetLastError();
	if (ok) { WaitForSingleObject(pi.hProcess, 5000); TerminateProcess(pi.hProcess, 1); CloseHandle(pi.hThread); CloseHandle(pi.hProcess); }
	DeleteProcThreadAttributeList(list);
	return error;
}

std::string state(const std::wstring& name, PSID sid)
{
	const fs::path folder = fs::path(local()) / "Packages" / name;
	std::string s;
	s += std::string(" mapping=") + (key(k_mappings + sid_text(sid)) ? "1" : "0");
	s += std::string(" storage=") + (key(k_storage + name) ? "1" : "0");
	std::error_code ec;
	s += std::string(" folder=") + (fs::exists(folder, ec) ? "1" : "0") + " AC=" + (fs::exists(folder / "AC", ec) ? "1" : "0") + " AC/Temp=" + (fs::exists(folder / "AC" / "Temp", ec) ? "1" : "0");
	PWSTR got = nullptr; const HRESULT hr = GetAppContainerFolderPath(sid_text(sid).c_str(), &got); if (got) CoTaskMemFree(got);
	char b[40]; std::snprintf(b, sizeof b, " folderpath=%08lx", static_cast<unsigned long>(hr)); s += b;
	return s;
}

void report(const char* what, const std::wstring& name, PSID sid)
{
	const std::string before = state(name, sid);
	const DWORD error = start(sid);
	std::printf("%-34s%s start=%lu after:%s\n", what, before.c_str(), error, state(name, sid).c_str());
}

int main()
{
	const std::wstring name = L"snk.probe.damage";
	const fs::path folder = fs::path(local()) / "Packages" / name;
	const auto fresh = [&] { DeleteAppContainerProfile(name.c_str()); PSID sid = nullptr; const HRESULT hr = CreateAppContainerProfile(name.c_str(), name.c_str(), L"probe", nullptr, 0, &sid); if (FAILED(hr)) std::printf("create %08lx\n", static_cast<unsigned long>(hr)); return sid; };
	PSID sid = fresh();
	report("whole", name, sid);
	std::error_code ec;
	fs::remove_all(folder / "AC" / "Temp", ec); report("no AC/Temp", name, sid);
	sid = fresh(); fs::remove_all(folder / "AC", ec); report("no AC", name, sid);
	sid = fresh(); fs::remove_all(folder, ec); report("no folder", name, sid);
	{ PSID again = nullptr; const HRESULT hr = CreateAppContainerProfile(name.c_str(), name.c_str(), L"probe", nullptr, 0, &again); std::printf("create over 'no folder' -> %08lx\n", static_cast<unsigned long>(hr)); report("  then", name, sid); }
	sid = fresh(); fs::remove_all(folder / "AC", ec); { FILE* f = _wfopen((folder / "AC").c_str(), L"w"); if (f) std::fclose(f); } report("AC is a file", name, sid);
	{ const HRESULT d = DeleteAppContainerProfile(name.c_str()); std::printf("delete with AC a file -> %08lx\n", static_cast<unsigned long>(d)); }
	sid = fresh(); RegDeleteTreeW(HKEY_CURRENT_USER, (k_mappings + sid_text(sid)).c_str()); report("no mapping key", name, sid);
	{ PSID again = nullptr; const HRESULT hr = CreateAppContainerProfile(name.c_str(), name.c_str(), L"probe", nullptr, 0, &again); std::printf("create over 'no mapping' -> %08lx\n", static_cast<unsigned long>(hr)); report("  then", name, sid); }
	sid = fresh(); RegDeleteTreeW(HKEY_CURRENT_USER, (k_storage + name).c_str()); report("no storage key", name, sid);
	sid = fresh(); DeleteAppContainerProfile(name.c_str()); report("deleted profile", name, sid);
	report("deleted, second start", name, sid);
	sid = fresh(); { HANDLE hold = CreateFileW((folder / "AC" / "held.txt").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr); const HRESULT d = DeleteAppContainerProfile(name.c_str()); std::printf("delete with a held file -> %08lx\n", static_cast<unsigned long>(d)); report("  then", name, sid); CloseHandle(hold); }

	std::printf("--- race: what the one told 'already exists' sees at once\n");
	const std::wstring raced = L"snk.probe.race";
	for (int round = 0; round < 30; ++round) {
		DeleteAppContainerProfile(raced.c_str());
		std::atomic<int> ready{ 0 }; std::string lines[4];
		std::vector<std::thread> t;
		for (int i = 0; i < 4; ++i) t.emplace_back([&, i] {
			++ready; while (ready < 4) {}
			const auto from = clk::now(); PSID s = nullptr;
			HRESULT hr = CreateAppContainerProfile(raced.c_str(), raced.c_str(), L"probe", nullptr, 0, &s);
			const auto us = std::chrono::duration_cast<std::chrono::microseconds>(clk::now() - from).count();
			char b[80]; std::snprintf(b, sizeof b, "  #%d create=%08lx in %lld us", i, static_cast<unsigned long>(hr), static_cast<long long>(us)); lines[i] = b;
			if (hr == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS)) DeriveAppContainerSidFromAppContainerName(raced.c_str(), &s);
			if (s) { const std::string seen = state(raced, s); const DWORD e = start(s); lines[i] += seen + " start=" + std::to_string(e); Sleep(500); lines[i] += " later=" + std::to_string(start(s)); }
		});
		for (auto& x : t) x.join();
		std::printf("round %d\n%s\n%s\n%s\n%s\n", round, lines[0].c_str(), lines[1].c_str(), lines[2].c_str(), lines[3].c_str());
	}
	DeleteAppContainerProfile(raced.c_str()); DeleteAppContainerProfile(name.c_str());
}
