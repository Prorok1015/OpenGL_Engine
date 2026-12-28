#pragma once
#include <snk/render/shader/rnd_scene_shader_desc.h>

#include <algorithm>

namespace rnd
{
	inline bool has_stages(const shader_config::constant_data& cdata)
	{
		return std::ranges::any_of(cdata.program, [](const res::tag& stage) { return stage.is_valid(); });
	}
}
