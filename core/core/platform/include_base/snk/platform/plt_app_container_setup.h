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
	// How app_container::ensure makes a profile without a race between processes (#2113). Windows makes it in several steps, and
	// answers "it exists" from the first one: ok() says that there is a profile, only a start in it shows that it is whole.
	struct app_container_setup
	{
		static constexpr std::chrono::milliseconds default_wait{ 10'000 };
		// run_process: `error` starts with this when Windows refused the start itself, not a step before it.
		static constexpr std::string_view start_refused = "cannot start confined";

		// Waits at most `wait` for another process that makes the same profile.
		SNK_API static std::shared_ptr<const app_container> ensure(std::wstring name, std::chrono::milliseconds wait = default_wait,
			std::stop_token stop = {});

		// Removes a profile no child starts in and makes it again, unless its generation is not `seen` any more: then another
		// process has done so since. busy() without the lock: a profile is not removed under another maker.
		SNK_API static std::shared_ptr<const app_container> renew(std::wstring name, std::string_view seen, std::chrono::milliseconds wait,
			std::stop_token stop);

		// Which renewal the profile is of; empty for one that was never renewed.
		SNK_API static std::string generation(const std::wstring& name);

		// The container is not ok() because of another process, not because this system cannot have it. A later try may do; a
		// child that needs it is not to be started without it.
		SNK_API static bool busy(const app_container& container);

		// Held while the profile is made: a file of the user, so it also covers another session of theirs and an elevated
		// process, and the system lets go of it when its holder dies. `failed` where there is no AppContainer.
		SNK_API static lock_attempt lock(const std::wstring& name);
	};
}
