#pragma once
#include <cstdint>
#include <optional>
#include <vector>

namespace edt
{
	// What a drag in the Scene view changed of a point or spot light; an unset field keeps what the file says.
	struct light_change
	{
		std::vector<std::uint64_t> path;
		std::optional<float> range;
		std::optional<float> inner_angle;
		std::optional<float> outer_angle;
	};
}
