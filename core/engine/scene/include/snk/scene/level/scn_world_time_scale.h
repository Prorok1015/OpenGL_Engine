#pragma once
#include <boost/describe.hpp>
#include <cstdint>

namespace scn
{
	// Which time a world runs on (UI_SURFACES 4.1): `scaled` takes the set's time scale, `unscaled` ignores it, so a pause
	// menu answers while the game stands at time scale 0. Mode and fixed steps follow the set either way.
	enum class world_time_scale : std::uint8_t
	{
		scaled,
		unscaled,
	};
	BOOST_DESCRIBE_ENUM(world_time_scale, scaled, unscaled)
}
