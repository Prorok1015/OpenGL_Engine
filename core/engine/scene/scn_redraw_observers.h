#pragma once
#include <snk/common/snk_api.h>
#include <entt/entity/fwd.hpp>

namespace scn::detail
{
	// Asks the cameras of the world for a redraw (request_redraw) when a component that shows in a picture is made, patched,
	// replaced or removed (#1626). Once per registry, before anything is spawned into it.
	SNK_API void attach_redraw_observers(entt::registry& world);
}
