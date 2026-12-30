#pragma once

namespace core::thread
{
	// False: std::thread cannot start one. A browser page without SharedArrayBuffer is such a platform (#2281).
#if defined(__EMSCRIPTEN__) && !defined(__EMSCRIPTEN_PTHREADS__)
	inline constexpr bool available = false;
#else
	inline constexpr bool available = true;
#endif
}
