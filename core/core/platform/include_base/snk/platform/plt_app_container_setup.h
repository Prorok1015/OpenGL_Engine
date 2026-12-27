#pragma once
#include <chrono>
#include <memory>
#include <string>
#include <snk/common/snk_api.h>
#include <snk/platform/plt_file_lock.h>
#include <snk/platform/plt_process.h>

// Base only (include_base/, not installed in the SDK).
namespace platform
{
	// How app_container::ensure makes a profile without a race between processes (#2113). Windows makes it in several steps
	// (registry, folder): a second maker gets an error or, told that the profile exists, starts a child in a half-made one.
	struct app_container_setup
	{
		static constexpr std::chrono::milliseconds default_wait{ 10'000 };

		// Waits at most `wait` for another process that makes the same profile.
		SNK_API static std::shared_ptr<const app_container> ensure(std::wstring name, std::chrono::milliseconds wait = default_wait);

		// The container is not ok() because of another process, not because this system cannot have it. A later try may do; a
		// child that needs it is not to be started without it.
		SNK_API static bool busy(const app_container& container);

		// Held while the profile is made: a file of the user, so it also covers another session of theirs and an elevated
		// process, and the system lets go of it when its holder dies. `failed` where there is no AppContainer.
		SNK_API static lock_attempt lock(const std::wstring& name);
	};
}
