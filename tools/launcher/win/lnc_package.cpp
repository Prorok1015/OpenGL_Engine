#include "lnc_package.h"
#include "lnc_net.h"
#include "lnc_text.h"
#include <windows.h>
#include <bcrypt.h>
#include <shlobj.h>
#include <array>
#include <chrono>
#include <fstream>
#include <optional>
#include <system_error>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

namespace {
	struct owned_handle
	{
		HANDLE value = nullptr;

		explicit owned_handle(HANDLE handle) : value(handle) {}
		owned_handle(const owned_handle&) = delete;
		owned_handle& operator=(const owned_handle&) = delete;
		~owned_handle()
		{
			if (value) CloseHandle(value);
		}
	};

	std::optional<std::string> sha256_of(const fs::path& file, const lnc::try_again& again, const std::stop_token& stop)
	{
		BCRYPT_HASH_HANDLE hash = nullptr;
		if (BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash, nullptr, 0, nullptr, 0, 0) != 0) return std::nullopt;

		std::ifstream in;
		do {
			in.open(file, std::ios::binary);
		} while (!in.is_open() && again());
		std::vector<char> buffer(1024u * 1024u);
		std::array<UCHAR, 32> digest{};
		bool good = in.is_open();
		while (good && in) {
			in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
			good = !in.bad() && !stop.stop_requested()
				&& BCryptHashData(hash, reinterpret_cast<PUCHAR>(buffer.data()), static_cast<ULONG>(in.gcount()), 0) == 0;
		}
		good = good && BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) == 0;
		BCryptDestroyHash(hash);
		if (!good) return std::nullopt;

		std::string out;
		for (const UCHAR byte : digest) {
			constexpr std::string_view k_digits = "0123456789abcdef";
			out += k_digits[byte >> 4];
			out += k_digits[byte & 15];
		}
		return out;
	}

	// tar.exe is part of Windows since 10 1803. Both paths are relative and ASCII: it reads its arguments in the code page.
	std::string unpack(const fs::path& package, const fs::path& folder, const std::stop_token& stop)
	{
		wchar_t system[MAX_PATH];
		const UINT size = GetSystemDirectoryW(system, MAX_PATH);
		if (size == 0 || size >= MAX_PATH) return "Windows does not name its system folder";
		const std::wstring tar = std::wstring(system, size) + L"\\tar.exe";
		std::wstring command = L"\"" + tar + L"\" -xf \"..\\" + package.filename().native() + L"\"";

		STARTUPINFOW start{};
		start.cb = sizeof(start);
		PROCESS_INFORMATION process{};
		if (!CreateProcessW(tar.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, folder.c_str(), &start, &process)) {
			return "Cannot start tar.exe of Windows: " + lnc::error_text(GetLastError());
		}
		const owned_handle running(process.hProcess);
		const owned_handle thread(process.hThread);
		while (WaitForSingleObject(running.value, 200) == WAIT_TIMEOUT) {
			if (!stop.stop_requested()) continue;
			TerminateProcess(running.value, 1);
			WaitForSingleObject(running.value, INFINITE);
			return "Cancelled";
		}
		DWORD code = 1;
		GetExitCodeProcess(running.value, &code);
		if (code == 0) return {};
		std::error_code error;
		const auto space = fs::space(folder, error);
		if (!error && space.available < 100'000'000) return "The disk is full";
		return "The package does not unpack (tar.exe: " + std::to_string(code) + ")";
	}

	std::string unpack_and_place(const std::string& tag, const lnc::install_store& store, const lnc::progress_sink& progress,
		const std::stop_token& stop)
	{
		std::string error;
		const auto folder = store.begin_install(tag, error);
		if (!folder) return error;
		progress({ "Unpacking", 0, 0 });
		error = unpack(store.ready_download(tag), *folder, stop);
		return error.empty() ? store.finish_install(tag, lnc::patience(progress, stop)) : error;
	}

	// Installs the archive at store.ready_download(tag).
	std::string install_ready(const std::string& sha256, const std::string& tag, const lnc::install_store& store,
		const lnc::progress_sink& progress, const std::stop_token& stop)
	{
		progress({ "Checking", 0, 0 });
		const fs::path package = store.ready_download(tag);
		const auto hash = sha256_of(package, lnc::patience(progress, stop), stop);
		std::string error;
		bool keep = true;
		if (!hash) {
			error = "The download cannot be read back";
		} else if (*hash != sha256) {
			error = "The download is damaged: its SHA-256 is not the one of the release";
			keep = false;
		} else {
			error = unpack_and_place(tag, store, progress, stop);
			keep = !error.empty();
		}
		if (stop.stop_requested() && !error.empty()) error = "Cancelled";
		std::error_code ignored;
		if (!keep || stop.stop_requested()) fs::remove(package, ignored);
		return error;
	}

	// Where New Project of the editor starts. Never the folder of the version: Remove takes that one away.
	fs::path documents()
	{
		for (const KNOWNFOLDERID& id : { FOLDERID_Documents, FOLDERID_Profile }) {
			PWSTR text = nullptr;
			fs::path folder;
			if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &text))) folder = text;
			CoTaskMemFree(text);
			std::error_code error;
			if (!folder.empty() && fs::is_directory(folder, error)) return folder;
		}
		return {};
	}

	std::string room_for(const fs::path& folder, std::uint64_t package_size)
	{
		// The archive and what it unpacks to, about five times its size (0.4.0: 241 MB and 1.2 GB).
		const std::uint64_t needed = package_size * 6;
		std::error_code error;
		const auto space = fs::space(folder, error);
		if (error || space.available >= needed) return {};
		return "Not enough space on the disk: about " + std::to_string(needed / 1'000'000) + " MB is needed";
	}

	std::string expected_sum(const lnc::release_entry& release, const std::stop_token& stop, std::string& sum)
	{
		std::optional<std::string> sums;
		if (!release.sums_url.empty()) {
			lnc::http_answer answer = lnc::http_get(release.sums_url, stop);
			if (!answer.error.empty()) return answer.error;
			if (answer.status != 200) return "The checksums of the release do not load: " + std::to_string(answer.status);
			sums = std::move(answer.body);
		}
		std::string error;
		sum = lnc::package_sum(release, sums, error);
		return error;
	}

	std::string prepare(const lnc::install_store& store, const std::string& tag, std::uint64_t size)
	{
		if (std::string problem = store.place_problem(tag); !problem.empty()) return problem;
		const fs::path folder = store.ready_download(tag).parent_path();
		std::error_code error;
		fs::create_directories(folder, error);
		if (error) return "Cannot make the folder of the versions: " + error.message();
		return room_for(folder, size);
	}

	std::string download_package(const lnc::release_entry& release, const lnc::install_store& store, const lnc::progress_sink& progress,
		const std::stop_token& stop)
	{
		const fs::path ready = store.ready_download(release.tag);
		std::error_code failed;
		if (fs::file_size(ready, failed) == release.package_size && !failed) return {};

		const fs::path partial = store.partial_download(release.tag);
		std::string error = lnc::download(release.package_url, partial, release.package_size,
			[&](std::uint64_t done) { progress({ "Downloading", done, release.package_size }); }, stop);
		if (!error.empty()) return error;
		const lnc::try_again again = lnc::patience(progress, stop);
		do {
			fs::rename(partial, ready, failed);
		} while (failed && again());
		return failed ? "Cannot keep the download, another program may be reading it: " + failed.message() : std::string{};
	}
}

lnc::try_again lnc::patience(const progress_sink& progress, std::stop_token stop)
{
	return [progress, stop = std::move(stop), until = std::optional<std::chrono::steady_clock::time_point>{}]() mutable {
		const auto now = std::chrono::steady_clock::now();
		if (!until) until = now + std::chrono::seconds(15);
		if (stop.stop_requested() || now >= *until) return false;
		progress({ "Another program reads the files, waiting to install", 0, 0 });
		Sleep(500);
		return !stop.stop_requested();
	};
}

std::string lnc::install_release(const release_entry& release, const install_store& store, const progress_sink& progress, std::stop_token stop)
{
	std::string sum;
	std::string error = prepare(store, release.tag, release.package_size);
	if (error.empty()) error = expected_sum(release, stop, sum);
	if (error.empty()) error = download_package(release, store, progress, stop);
	if (error.empty()) error = install_ready(sum, release.tag, store, progress, stop);
	store.remove_leftovers();
	return error;
}

std::string lnc::install_package(const fs::path& package, const std::string& sha256, const std::string& tag, const install_store& store,
	const progress_sink& progress, std::stop_token stop)
{
	std::error_code failed;
	const std::uint64_t size = fs::file_size(package, failed);
	if (failed) return "Cannot read the package: " + failed.message();

	std::string error = prepare(store, tag, size);
	if (error.empty()) {
		fs::copy_file(package, store.ready_download(tag), fs::copy_options::overwrite_existing, failed);
		if (failed) error = "Cannot copy the package: " + failed.message();
	}
	if (error.empty()) error = install_ready(sha256, tag, store, progress, stop);
	store.remove_leftovers();
	return error;
}

std::string lnc::start_editor(const installed_version& version, const fs::path& project)
{
	std::wstring command = L"\"" + version.editor.native() + L"\"";
	if (!project.empty()) command += L" --project \"" + project.native() + L"\"";

	STARTUPINFOW start{};
	start.cb = sizeof(start);
	PROCESS_INFORMATION process{};
	const fs::path folder = documents();
	if (!CreateProcessW(version.editor.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, folder.empty() ? nullptr : folder.c_str(),
			&start, &process)) {
		return "Cannot start the editor of " + version.tag + ": " + error_text(GetLastError());
	}
	CloseHandle(process.hThread);
	CloseHandle(process.hProcess);
	return {};
}
