#include "lnc_window.h"
#include "lnc_net.h"
#include "lnc_package.h"
#include "lnc_recycle.h"
#include "lnc_text.h"
#include <snk/launcher/lnc_install_store.h>
#include <snk/launcher/lnc_release_list.h>
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <algorithm>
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

	std::string install_from_github(const std::string& tag, const lnc::install_store& store, const lnc::progress_sink& progress)
	{
		const lnc::http_answer answer = lnc::http_get(lnc::k_releases_url, {});
		if (!answer.error.empty()) return answer.error;
		const lnc::release_list list = lnc::parse_release_answer(answer.status, answer.body);
		if (!list.error.empty()) return list.error;
		const auto release = std::ranges::find(list.releases, tag, &lnc::release_entry::tag);
		return release == list.releases.end() ? "There is no release " + tag : lnc::install_release(*release, store, progress, {});
	}

	// Without a window, for scripts and CI:
	//   --install <tag> --root <folder>
	//   --install-file <zip> --sha256 <hex> --tag <tag> --root <folder>
	//   --remove <tag> --root <folder>: for good when the version does not fit into the Recycle Bin, nobody is asked
	int run_silently(const std::vector<std::wstring>& args)
	{
		std::map<std::wstring, std::wstring> named;
		for (std::size_t i = 0; i + 1 < args.size(); i += 2) named[args[i]] = args[i + 1];
		const lnc::install_store store(named[L"--root"]);
		if (named[L"--root"].empty()) {
			say("--root is missing\n");
			return 2;
		}
		store.remove_leftovers();
		if (named.contains(L"--remove")) {
			const lnc::removal outcome = store.remove(lnc::to_utf8(named[L"--remove"]), [](const std::filesystem::path& folder) { return lnc::recycle(folder, nullptr); },
				lnc::patience([](const lnc::install_progress&) {}, {}));
			say(outcome.error.empty() ? "Removed\n" : outcome.error + "\n");
			for (const std::filesystem::path& file : outcome.persons) say(lnc::to_utf8(file.native()) + "\n");
			return outcome.error.empty() ? 0 : 1;
		}
		std::string said;
		const auto progress = [&said](const lnc::install_progress& step) {
			if (said != step.stage) say(std::string(step.stage) + "\n");
			said = step.stage;
		};
		const std::string error = named.contains(L"--install")
			? install_from_github(lnc::to_utf8(named[L"--install"]), store, progress)
			: lnc::install_package(named[L"--install-file"], lnc::to_utf8(named[L"--sha256"]), lnc::to_utf8(named[L"--tag"]), store, progress, {});
		say(error.empty() ? "Installed\n" : error + "\n");
		return error.empty() ? 0 : 1;
	}
}

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int show)
{
	const std::vector<std::wstring> args = arguments();
	if (!args.empty() && (args.front().starts_with(L"--install") || args.front() == L"--remove")) return run_silently(args);

	const HANDLE only_one = CreateMutexW(nullptr, TRUE, L"Local\\SnakeLauncher");
	if (only_one && GetLastError() == ERROR_ALREADY_EXISTS) {
		// Without a window it is starting, or its window is closed and it ends within seconds.
		DWORD waited = WAIT_TIMEOUT;
		for (int i = 0; i < 50 && waited == WAIT_TIMEOUT; ++i) {
			if (const HWND window = FindWindowW(lnc::k_window_class, nullptr)) {
				ShowWindow(window, SW_RESTORE);
				SetForegroundWindow(window);
				return 0;
			}
			waited = WaitForSingleObject(only_one, 200);
		}
		if (waited == WAIT_TIMEOUT) {
			MessageBoxW(nullptr, L"The launcher is still closing. Start it again in a moment.", L"Snake Launcher", MB_ICONINFORMATION);
			return 0;
		}
	}
	const std::filesystem::path root = versions_folder();
	if (root.empty()) {
		MessageBoxW(nullptr, L"Windows does not name the folder for programs of this user.", L"Snake Launcher", MB_ICONERROR);
		return 1;
	}
	return lnc::run_window(instance, show, root);
}
