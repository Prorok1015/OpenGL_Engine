#include "lnc_package.h"
#include "lnc_net.h"
#include "lnc_text.h"
#include <windows.h>
#include <bcrypt.h>
#include <array>
#include <fstream>
#include <optional>
#include <system_error>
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

	std::optional<std::string> sha256_of(const fs::path& file, const std::stop_token& stop)
	{
		BCRYPT_HASH_HANDLE hash = nullptr;
		if (BCryptCreateHash(BCRYPT_SHA256_ALG_HANDLE, &hash, nullptr, 0, nullptr, 0, 0) != 0) return std::nullopt;

		std::ifstream in(file, std::ios::binary);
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
	std::string unpack(const std::string& package_name, const fs::path& folder, const std::stop_token& stop)
	{
		wchar_t system[MAX_PATH];
		const UINT size = GetSystemDirectoryW(system, MAX_PATH);
		if (size == 0 || size >= MAX_PATH) return "Windows does not name its system folder";
		const std::wstring tar = std::wstring(system, size) + L"\\tar.exe";
		std::wstring command = L"\"" + tar + L"\" -xf \"..\\" + lnc::to_wide(package_name) + L"\"";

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
		return code == 0 ? std::string{} : "The package does not unpack (tar.exe: " + std::to_string(code) + ")";
	}

	std::string check_and_unpack(const std::string& sha256, const std::string& tag, const lnc::install_store& store,
		const lnc::progress_sink& progress, const std::stop_token& stop)
	{
		progress({ "Checking", 0, 0 });
		const fs::path package = store.download_file(tag);
		const auto hash = sha256_of(package, stop);
		if (stop.stop_requested()) return "Cancelled";
		if (!hash) return "The download cannot be read back";
		if (*hash != sha256) return "The download is damaged: its SHA-256 is not the one of the release";

		std::string error;
		const auto folder = store.begin_install(tag, error);
		if (!folder) return error;
		progress({ "Unpacking", 0, 0 });
		error = unpack(package.filename().string(), *folder, stop);
		return error.empty() ? store.finish_install(tag) : error;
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
		sum = release.package_sha256;
		if (!release.sums_url.empty()) {
			const lnc::http_answer sums = lnc::http_get(release.sums_url, stop);
			if (!sums.error.empty()) return sums.error;
			if (sums.status != 200) return "The checksums of the release do not load: " + std::to_string(sums.status);
			sum = lnc::find_sum(sums.body, release.package_name).value_or("");
		}
		return sum.empty() ? "The release has no checksum, so it is not installed" : "";
	}

	std::string prepare(const fs::path& file, std::uint64_t size)
	{
		std::error_code error;
		fs::create_directories(file.parent_path(), error);
		if (error) return "Cannot make the folder of the versions: " + error.message();
		return room_for(file.parent_path(), size);
	}
}

std::string lnc::install_release(const release_entry& release, const install_store& store, const progress_sink& progress, std::stop_token stop)
{
	const fs::path file = store.download_file(release.tag);
	std::string sum;
	std::string error = prepare(file, release.package_size);
	if (error.empty()) error = expected_sum(release, stop, sum);
	if (error.empty()) {
		error = download(release.package_url, file, release.package_size,
			[&](std::uint64_t done) { progress({ "Downloading", done, release.package_size }); }, stop);
	}
	if (error.empty()) error = check_and_unpack(sum, release.tag, store, progress, stop);
	store.remove_leftovers();
	return error;
}

std::string lnc::install_package(const fs::path& package, const std::string& sha256, const std::string& tag, const install_store& store,
	const progress_sink& progress, std::stop_token stop)
{
	if (!parse_tag(tag)) return "'" + tag + "' is not a version";
	std::error_code failed;
	const std::uint64_t size = fs::file_size(package, failed);
	if (failed) return "Cannot read the package: " + failed.message();

	const fs::path file = store.download_file(tag);
	std::string error = prepare(file, size);
	if (error.empty()) {
		fs::copy_file(package, file, fs::copy_options::overwrite_existing, failed);
		if (failed) error = "Cannot copy the package: " + failed.message();
	}
	if (error.empty()) error = check_and_unpack(sha256, tag, store, progress, stop);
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
	const fs::path folder = version.editor.parent_path().parent_path();
	if (!CreateProcessW(version.editor.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, folder.c_str(), &start, &process)) {
		return "Cannot start the editor of " + version.tag + ": " + error_text(GetLastError());
	}
	CloseHandle(process.hThread);
	CloseHandle(process.hProcess);
	return {};
}
