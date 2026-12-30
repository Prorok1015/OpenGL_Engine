#pragma once
#include <snk/common/snk_api.h>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace res {
	// Where a written file is not kept yet (#2281): the disk of a browser page is memory, and a copy of the player's
	// folder goes to the browser's storage in the background. This decides when to copy and which copy holds what.
	// One copy runs at a time; what is written during it goes with the next one. Main thread only.
	class SNK_API folder_keeper
	{
	public:
		// `start_copy` takes the files as they are at the call, copies them in the background and then calls finished().
		// It may call it before it returns.
		explicit folder_keeper(std::function<void()> start_copy);

		// Copies what is written now. The number of the copy that will hold it, for answer().
		std::uint64_t request();
		// The running copy ended: empty, or why the storage has the state of before.
		void finished(std::string error);

		// Nothing while the copy is not done; then empty when it is kept, or why it is not. A copy that failed is waited
		// for no longer once a later one succeeded: that one holds its files too.
		[[nodiscard]] std::optional<std::string> answer(std::uint64_t copy) const;
		[[nodiscard]] bool busy() const { return m_running; }

	private:
		void start();

		std::function<void()> m_start_copy;
		std::uint64_t m_started = 0;
		std::uint64_t m_kept = 0;
		bool m_running = false;
		bool m_again = false;
		std::string m_error;
	};
}
