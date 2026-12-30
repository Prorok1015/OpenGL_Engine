#include "lnc_window.h"
#include "lnc_package.h"
#include "lnc_text.h"
#include <snk/launcher/lnc_install_store.h>
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace {
	std::filesystem::path versions_folder()
	{
		PWSTR programs = nullptr;
		std::filesystem::path out;
		if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_UserProgramFiles, KF_FLAG_CREATE, nullptr, &programs))) out = std::filesystem::path(programs) / "Snake";
		CoTaskMemFree(programs);
		return out;
	}

	std::vector<std::wstring> arguments()
	{
		int count = 0;
		LPWSTR* list = CommandLineToArgvW(GetCommandLineW(), &count);
		std::vector<std::wstring> out;
		for (int i = 1; list && i < count; ++i) out.emplace_back(list[i]);
		LocalFree(list);
		return out;
	}

	void say(const std::string& text)
	{
		const HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
		if (!out || out == INVALID_HANDLE_VALUE) return;
		DWORD written = 0;
		WriteFile(out, text.data(), static_cast<DWORD>(text.size()), &written, nullptr);
	}

	// --install-file <zip> --sha256 <hex> --tag <tag> --root <folder>: an install without a window, for CI.
	int install_file(const std::vector<std::wstring>& args)
	{
		std::map<std::wstring, std::wstring> named;
		for (std::size_t i = 0; i + 1 < args.size(); i += 2) named[args[i]] = args[i + 1];
		const lnc::install_store store(named[L"--root"]);
		if (named[L"--root"].empty()) {
			say("--root is missing\n");
			return 2;
		}
		store.remove_leftovers();
		const std::string error = lnc::install_package(named[L"--install-file"], lnc::to_utf8(named[L"--sha256"]), lnc::to_utf8(named[L"--tag"]),
			store, [](const lnc::install_progress& step) { say(std::string(step.stage) + "\n"); }, {});
		say(error.empty() ? "Installed\n" : error + "\n");
		return error.empty() ? 0 : 1;
	}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show)
{
	const std::vector<std::wstring> args = arguments();
	if (!args.empty() && args.front() == L"--install-file") return install_file(args);

	const HANDLE only_one = CreateMutexW(nullptr, TRUE, L"Local\\SnakeLauncher");
	if (only_one && GetLastError() == ERROR_ALREADY_EXISTS) {
		if (const HWND window = FindWindowW(lnc::k_window_class, nullptr)) {
			ShowWindow(window, SW_RESTORE);
			SetForegroundWindow(window);
		}
		return 0;
	}
	const std::filesystem::path root = versions_folder();
	if (root.empty()) {
		MessageBoxW(nullptr, L"Windows does not name the folder for programs of this user.", L"Snake Launcher", MB_ICONERROR);
		return 1;
	}
	return lnc::run_window(instance, show, root);
}
