#pragma once
#include <snk/ecs/ecs_system.h>
#include <snk/common/snk_api.h>

namespace scn
{
	// scn::animation_system_matrix: the bone matrices of the skinned meshes. The clips are played by init_timeline_system.
	SNK_API void init_animation_system(ecs::system_factory& factory);
}
