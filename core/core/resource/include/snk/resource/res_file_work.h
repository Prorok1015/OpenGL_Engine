#pragma once
#include <snk/common/snk_threads.h>
#include <cstdint>

namespace res
{
	// Where a mount reads and writes its files.
	enum class file_work : std::uint8_t
	{
		own_threads,
		// Done before the call that asked returns: for a platform without threads (#2281). Such a mount watches no files and
		// is used from one thread.
		calling_thread,
	};

	inline constexpr file_work k_default_file_work = core::thread::available ? file_work::own_threads : file_work::calling_thread;
}
