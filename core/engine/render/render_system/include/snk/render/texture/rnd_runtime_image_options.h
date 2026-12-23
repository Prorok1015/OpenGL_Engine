#pragma once
#include <cstdint>

namespace rnd
{
	// How a runtime image is registered (#1610): passed by value to register_image / register_pixels, so it is in the module
	// layout key, frozen by size. A new field takes bytes of `reserved` (the size stays 8): minor. Any other change: major.
	struct runtime_image_options
	{
		// v1: first come, first served; there so an order can come without a change of layout.
		std::uint8_t priority = 0;
		// The texture only, no copy on the CPU: never evicted, and lost for good if its slot is emptied.
		bool pin = false;
		// Zero; read as the defaults of the fields added later.
		std::uint8_t reserved[6] = {};
	};
	static_assert(sizeof(runtime_image_options) == 8 && alignof(runtime_image_options) == 1);
}
