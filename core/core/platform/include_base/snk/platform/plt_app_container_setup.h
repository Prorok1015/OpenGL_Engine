#pragma once
#include <chrono>
#include <memory>
#include <stop_token>
#include <string>
#include <string_view>
#include <snk/common/snk_api.h>
#include <snk/platform/plt_file_lock.h>
#include <snk/platform/plt_process.h>

// Base only (include_base/, not installed in the SDK).
namespace platform
{
	// How app_container::ensure makes a profile without a race between processes (#2113). Of two that make it at once Windows may
	// refuse one, and what that one takes back (the SID's key in the registry) leaves the other a profile no child ever starts in:
	// ERROR_FILE_NOT_FOUND. CreateAppContainerProfile over such a profile makes it whole, so asking again is the repair.
	struct app_container_setup
	{
		static constexpr std::chrono::milliseconds default_wait{ 10'000 };
		// run_process: `error` starts with this when Windows refused the start itself, not a step before it.
		static constexpr std::string_view start_refused = "cannot start confined";
		// The same when the system was short of memory or handles or the program is open for writing (a virus scanner): that
		// says nothing about the container.
		static constexpr std::string_view start_not_now = "the system cannot start confined now";

		// Waits at most `wait` for another process that makes the same profile.
		SNK_API static std::shared_ptr<const app_container> ensure(std::wstring name, std::chrono::milliseconds wait = default_wait,
			std::stop_token stop = {});

		// The container is not ok() because of another process or a stop, not because this system cannot have it. A later try may do; a
		// child that needs it is not to be started without it.
		SNK_API static bool busy(const app_container& container);

		// What ensure got of the lock. Without `acquired` a refused start may still be another process's doing.
		SNK_API static lock_outcome turn(const app_container& container);

		// Held while the profile is made: a file of the user, so it also covers another session of theirs and an elevated
		// process, and the system lets go of it when its holder dies. `failed` where there is no AppContainer.
		SNK_API static lock_attempt lock(const std::wstring& name);
	};
}
