#pragma once
#include <snk/common/snk_api.h>
#include <snk/resource/res_memory.h>

namespace rnd
{
	// What the renderer's resource types hold (res::resource_sizes): geometry and fonts.
	SNK_API std::optional<res::resource_size> size_of_render_resource(const res::resource_entry& resource);
}
