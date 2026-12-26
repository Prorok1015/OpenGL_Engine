#pragma once
#include <snk/common/snk_api.h>

// Base only (include_base/, not installed in the SDK).
namespace plt
{
	// Puts the calling thread before the ordinary ones, for work whose delay a person hears. A little, and only where the system
	// allows it without special rights: false changes nothing and is no error.
	SNK_API bool raise_thread_priority() noexcept;
}
