#pragma once
#include <snk/common/snk_api.h>

namespace ds { class memory_rows; }

namespace scn
{
	class context_manager;

	// The components of every world for the memory report (#1816): of the engine's types the bytes their pools hold, without what a
	// component points to; of the game module's types the components themselves, and of those without a C++ type only how many there
	// are. Main thread, between frames.
	SNK_API void report_component_memory(context_manager& contexts, ds::memory_rows& rows);
}
