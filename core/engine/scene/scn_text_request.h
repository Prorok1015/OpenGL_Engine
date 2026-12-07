#pragma once

#include <snk/render/text/rnd_text_frame.h>
#include <snk/render/text/rnd_text_layout.h>
#include <snk/render/text/rnd_text_services.h>
#include <snk/scene/scn_text.h>

// The public text types to the layout's (EPIC-68 sections 4.3, 4.4): scn::measure_text and the render extractor read
// a text_component the same way.
namespace scn::detail
{
	// The public enums and the layout's are separate types (a module never sees the layout's): same values.
	static_assert(static_cast<int>(scn::text_wrap::none) == static_cast<int>(rnd::text_wrap::none));
	static_assert(static_cast<int>(scn::text_wrap::word) == static_cast<int>(rnd::text_wrap::word));
	static_assert(static_cast<int>(scn::text_wrap::character) == static_cast<int>(rnd::text_wrap::character));
	static_assert(static_cast<int>(scn::text_overflow::visible) == static_cast<int>(rnd::text_overflow::visible));
	static_assert(static_cast<int>(scn::text_overflow::clip) == static_cast<int>(rnd::text_overflow::clip));
	static_assert(static_cast<int>(scn::text_overflow::ellipsis) == static_cast<int>(rnd::text_overflow::ellipsis));
	static_assert(static_cast<int>(scn::text_align_h::left) == static_cast<int>(rnd::text_align_h::left));
	static_assert(static_cast<int>(scn::text_align_h::center) == static_cast<int>(rnd::text_align_h::center));
	static_assert(static_cast<int>(scn::text_align_h::right) == static_cast<int>(rnd::text_align_h::right));
	static_assert(static_cast<int>(scn::text_align_v::top) == static_cast<int>(rnd::text_align_v::top));
	static_assert(static_cast<int>(scn::text_align_v::middle) == static_cast<int>(rnd::text_align_v::middle));
	static_assert(static_cast<int>(scn::text_align_v::bottom) == static_cast<int>(rnd::text_align_v::bottom));

	inline rnd::text_request layout_request_of(const scn::text_measure_request& request)
	{
		rnd::text_request out;
		out.text = request.text;
		out.size = request.size;
		out.box = request.box;
		out.wrap = static_cast<rnd::text_wrap>(request.wrap);
		out.overflow = static_cast<rnd::text_overflow>(request.overflow);
		out.max_lines = request.max_lines;
		out.line_spacing = request.line_spacing;
		out.align_h = static_cast<rnd::text_align_h>(request.align_h);
		out.align_v = static_cast<rnd::text_align_v>(request.align_v);
		return out;
	}

	static_assert(static_cast<int>(scn::text_render_mode::blend) == static_cast<int>(rnd::text_render_mode::blend));
	static_assert(static_cast<int>(scn::text_render_mode::cutout) == static_cast<int>(rnd::text_render_mode::cutout));
}
