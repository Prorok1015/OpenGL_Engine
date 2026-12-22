#pragma once

#include <snk/common/snk_api.h>

#include <optional>
#include <string>

namespace rnd
{
	// Why a material with this vertex shader cannot draw the frame's vertex stream (rnd::stream_vertex): the stream has
	// position at location 0, uv at 1 and colour at 2. Told from the `layout (location = N) in` declarations of the
	// source as written: an include is not followed and every #if branch counts. Empty when it can.
	SNK_API std::optional<std::string> stream_layout_problem(const std::string& vertex_source);
}
