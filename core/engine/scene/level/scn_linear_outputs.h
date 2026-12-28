#pragma once
#include "scn_shown_textures.h"
#include "scn_texture_views.h"
#include <memory_resource>
#include <vector>

namespace rnd { struct frame_context; }

namespace scn::detail
{
	// Marks the views of an embedded world whose picture only materials of linear views read (texture_view::linear_output): they
	// draw linear light and the tone curve is the reader's alone, or bright places would go through it twice (EPIC-86 section
	// 7.5). A picture that is laid over the screen, or read by anything else, stays a finished one. Takes nothing from the heap.
	void mark_linear_outputs(std::pmr::vector<texture_view>& views, const std::pmr::vector<shown_texture>& shown, const rnd::frame_context& context);
}
