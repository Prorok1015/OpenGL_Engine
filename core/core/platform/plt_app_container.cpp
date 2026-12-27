// Its own translation unit (#1179): only the editor calls ensure(), so a static game.exe that links plt_process never pulls
// this object in, and with it no userenv.dll import.
#include <snk/platform/plt_process.h>
#include <snk/platform/plt_app_container_setup.h>
#include <snk/platform/plt_file_lock.h>
#include "plt_app_container_state.h"
#include <chrono>
#include <memory>
#include <string>
#include <utility>

#ifdef _WIN32
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <cstdint>
#include <filesystem>
#include <format>
#include <system_error>
#include <thread>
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

	std::string hresult_text(HRESULT result)
	{
		return std::format("{} (HRESULT {:#010x})", std::error_code{ static_cast<int>(HRESULT_CODE(result)), std::system_category() }.message(),
			static_cast<std::uint32_t>(result));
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

	platform::lock_attempt wait_for_lock(const std::wstring& name, std::chrono::milliseconds wait)
	{
		const auto deadline = std::chrono::steady_clock::now() + wait;
		for (;;) {
			platform::lock_attempt attempt = platform::app_container_setup::lock(name);
			if (attempt.outcome != platform::lock_outcome::held || std::chrono::steady_clock::now() >= deadline) return attempt;
			std::this_thread::sleep_for(std::chrono::milliseconds(20));
		}
	}
}

platform::lock_attempt platform::app_container_setup::lock(const std::wstring& name)
{
	const DWORD size = GetEnvironmentVariableW(L"LOCALAPPDATA", nullptr, 0);
	std::wstring base(size, L'\0');
	if (size != 0) base.resize(GetEnvironmentVariableW(L"LOCALAPPDATA", base.data(), size));
	if (base.empty()) {
		lock_attempt none;
		none.error = "LOCALAPPDATA is not set";
		return none;
	}
	return file_lock::acquire(fs::path(base) / "snk", fs::path("app_container") / (name + L".lock"));
}

std::shared_ptr<const platform::app_container> platform::app_container_setup::ensure(std::wstring name, std::chrono::milliseconds wait)
{
	auto held = std::make_unique<app_container::state>();
	held->name = std::move(name);
	const auto done = [&held] { return std::shared_ptr<const app_container>(new app_container(std::move(held))); };
	if (held->name.empty()) {
		held->error = "the AppContainer has no name";
		return done();
	}
	const std::string name_text = fs_paths::utf8_of(fs::path(held->name));
	const lock_attempt turn = wait_for_lock(held->name, wait);
	if (turn.outcome == lock_outcome::held) {
		held->busy = true;
		held->error = std::format("another process has been making the AppContainer profile '{}' for more than {} ms, try again", name_text,
			wait.count());
		return done();
	}
	if (!turn.lock) {
		egLOG_WARN("platform", "the AppContainer profile '{}' is made without the lock that keeps other processes from it: {}", name_text, turn.error);
	}
	constexpr int k_attempts = 5;
	HRESULT made = E_FAIL;
	for (int attempt = 1; attempt <= k_attempts; ++attempt) {
		made = make_or_find_profile(held->name, held->sid);
		if (SUCCEEDED(made)) return done();
		egLOG_WARN("platform", "cannot make the AppContainer profile '{}', attempt {} of {}: {}", name_text, attempt, k_attempts, hresult_text(made));
		if (attempt < k_attempts) std::this_thread::sleep_for(std::chrono::milliseconds(50 * attempt));
	}
	// Without the lock another process may still be the reason.
	held->busy = !turn.lock;
	held->error = std::format("cannot make the AppContainer profile '{}': {}", name_text, hresult_text(made));
	return done();
}

#else

platform::lock_attempt platform::app_container_setup::lock(const std::wstring&)
{
	lock_attempt none;
	none.error = "this system has no AppContainer";
	return none;
}

std::shared_ptr<const platform::app_container> platform::app_container_setup::ensure(std::wstring name, std::chrono::milliseconds)
{
	auto held = std::make_unique<app_container::state>();
	held->name = std::move(name);
	held->error = "this system has no AppContainer";
	return std::shared_ptr<const app_container>(new app_container(std::move(held)));
}

#endif
