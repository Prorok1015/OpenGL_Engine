// Its own translation unit (#1179): only the editor calls ensure(), so a static game.exe that links plt_process never pulls
// this object in, and with it no userenv.dll import.
#include <snk/platform/plt_process.h>
#include <snk/platform/plt_app_container_setup.h>
#include <snk/platform/plt_file_lock.h>
#include "plt_app_container_state.h"
#include <chrono>
#include <memory>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>

#ifdef _WIN32
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <system_error>
#include <thread>
#include <shlobj.h>
#include <userenv.h>
#endif

std::shared_ptr<const platform::app_container> platform::app_container::ensure(std::wstring name)
{
	return app_container_setup::ensure(std::move(name));
}

bool platform::app_container_setup::busy(const app_container& container)
{
	return container.m_state->busy;
}

#ifdef _WIN32

namespace
{
	namespace fs = std::filesystem;
	using namespace std::chrono_literals;

	std::string name_text(const std::wstring& name)
	{
		return fs_paths::utf8_of(fs::path(name));
	}

	std::string hresult_text(HRESULT result)
	{
		return std::format("{} (HRESULT {:#010x})", std::error_code{ static_cast<int>(HRESULT_CODE(result)), std::system_category() }.message(),
			static_cast<std::uint32_t>(result));
	}

	// Where the locks are: %LOCALAPPDATA%/snk/app_container, by the account and not by the environment, which the makers of one
	// profile need not share. SHGetFolderPathW, not SHGetKnownFolderPath: that one would bring in ole32.dll.
	std::optional<fs::path> lock_folder()
	{
		wchar_t local[MAX_PATH] = {};
		if (FAILED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, local)) || local[0] == L'\0') return std::nullopt;
		return fs::path(local) / "snk" / "app_container";
	}

	HRESULT make_or_find_profile(const std::wstring& name, PSID& sid)
	{
		sid = nullptr;
		HRESULT made = CreateAppContainerProfile(name.c_str(), name.c_str(), L"snk model decoder (#1054)", nullptr, 0, &sid);
		if (made == HRESULT_FROM_WIN32(ERROR_ALREADY_EXISTS)) {
			sid = nullptr;
			made = DeriveAppContainerSidFromAppContainerName(name.c_str(), &sid);
		}
		if (FAILED(made)) sid = nullptr;
		return made;
	}

	HRESULT make_with_retries(const std::wstring& name, PSID& sid, const std::stop_token& stop)
	{
		constexpr int k_attempts = 5;
		HRESULT made = E_FAIL;
		for (int attempt = 1; attempt <= k_attempts; ++attempt) {
			made = make_or_find_profile(name, sid);
			if (SUCCEEDED(made)) return made;
			egLOG_WARN("platform", "cannot make the AppContainer profile '{}', attempt {} of {}: {}", name_text(name), attempt, k_attempts, hresult_text(made));
			if (stop.stop_requested()) return made;
			if (attempt < k_attempts) std::this_thread::sleep_for(50ms * attempt);
		}
		return made;
	}

	platform::lock_attempt wait_for_lock(const std::wstring& name, std::chrono::milliseconds wait, const std::stop_token& stop)
	{
		const auto started = std::chrono::steady_clock::now();
		for (;;) {
			platform::lock_attempt attempt = platform::app_container_setup::lock(name);
			if (attempt.lock) return attempt;
			// A scanner may hold the file for a moment without sharing it: that is no `held`.
			const auto limit = attempt.outcome == platform::lock_outcome::held ? wait : std::min(wait, std::chrono::milliseconds(1000));
			if (stop.stop_requested() || std::chrono::steady_clock::now() - started >= limit) return attempt;
			std::this_thread::sleep_for(20ms);
		}
	}

	std::string why_no_lock(const platform::lock_attempt& attempt, std::chrono::milliseconds wait)
	{
		if (attempt.outcome == platform::lock_outcome::held) return std::format("another process has been making it for more than {} ms", wait.count());
		return "the lock that keeps other processes from it cannot be taken: " + attempt.error;
	}
}

platform::lock_attempt platform::app_container_setup::lock(const std::wstring& name)
{
	const std::optional<fs::path> folder = lock_folder();
	if (!folder) {
		lock_attempt none;
		none.error = "the system names no folder for the user's local data";
		return none;
	}
	return file_lock::acquire(folder->parent_path(), folder->filename() / (name + L".lock"));
}

std::string platform::app_container_setup::generation(const std::wstring& name)
{
	const std::optional<fs::path> folder = lock_folder();
	if (!folder) return {};
	std::ifstream file(*folder / (name + L".renewed"), std::ios::binary);
	std::string text;
	std::getline(file, text);
	return text;
}

std::shared_ptr<const platform::app_container> platform::app_container_setup::ensure(std::wstring name, std::chrono::milliseconds wait,
	std::stop_token stop)
{
	auto held = std::make_unique<app_container::state>();
	held->name = std::move(name);
	const auto done = [&held] { return std::shared_ptr<const app_container>(new app_container(std::move(held))); };
	if (held->name.empty()) {
		held->error = "the AppContainer has no name";
		return done();
	}
	const lock_attempt turn = wait_for_lock(held->name, wait, stop);
	if (turn.outcome == lock_outcome::held) {
		held->busy = true;
		held->error = std::format("cannot use the AppContainer profile '{}': {}, try again", name_text(held->name), why_no_lock(turn, wait));
		return done();
	}
	if (!turn.lock) egLOG_WARN("platform", "the AppContainer profile '{}': {}", name_text(held->name), why_no_lock(turn, wait));
	const HRESULT made = make_with_retries(held->name, held->sid, stop);
	if (SUCCEEDED(made)) return done();
	// Without the lock another process may still be the reason.
	held->busy = !turn.lock;
	held->error = std::format("cannot make the AppContainer profile '{}': {}{}", name_text(held->name), hresult_text(made),
		turn.lock ? std::string{} : "; " + why_no_lock(turn, wait));
	return done();
}

std::shared_ptr<const platform::app_container> platform::app_container_setup::renew(std::wstring name, std::string_view seen,
	std::chrono::milliseconds wait, std::stop_token stop)
{
	auto held = std::make_unique<app_container::state>();
	held->name = std::move(name);
	const auto done = [&held] { return std::shared_ptr<const app_container>(new app_container(std::move(held))); };
	const lock_attempt turn = wait_for_lock(held->name, wait, stop);
	if (!turn.lock) {
		held->busy = true;
		held->error = std::format("cannot repair the AppContainer profile '{}': {}, try again", name_text(held->name), why_no_lock(turn, wait));
		return done();
	}
	if (generation(held->name) == seen) {
		const HRESULT removed = DeleteAppContainerProfile(held->name.c_str());
		egLOG_WARN("platform", "no process starts in the AppContainer profile '{}': it is made again (removed: HRESULT {:#010x})", name_text(held->name),
			static_cast<std::uint32_t>(removed));
		std::ofstream(*lock_folder() / (held->name + L".renewed"), std::ios::binary | std::ios::trunc)
			<< std::format("{}.{}", GetCurrentProcessId(), std::chrono::system_clock::now().time_since_epoch().count());
	}
	const HRESULT made = make_with_retries(held->name, held->sid, stop);
	if (FAILED(made)) held->error = std::format("cannot make the AppContainer profile '{}' again: {}", name_text(held->name), hresult_text(made));
	return done();
}

#else

platform::lock_attempt platform::app_container_setup::lock(const std::wstring&)
{
	lock_attempt none;
	none.error = "this system has no AppContainer";
	return none;
}

std::string platform::app_container_setup::generation(const std::wstring&)
{
	return {};
}

std::shared_ptr<const platform::app_container> platform::app_container_setup::renew(std::wstring name, std::string_view, std::chrono::milliseconds,
	std::stop_token)
{
	return ensure(std::move(name));
}

std::shared_ptr<const platform::app_container> platform::app_container_setup::ensure(std::wstring name, std::chrono::milliseconds, std::stop_token)
{
	auto held = std::make_unique<app_container::state>();
	held->name = std::move(name);
	held->error = "this system has no AppContainer";
	return std::shared_ptr<const app_container>(new app_container(std::move(held)));
}

#endif
