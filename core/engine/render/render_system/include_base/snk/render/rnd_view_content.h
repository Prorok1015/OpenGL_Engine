#pragma once
#include <cstdint>

namespace res { class tag; }

namespace rnd
{
	// What a view that is not drawn again (scn::camera_refresh::on_request, #1626) asks of the renderer each frame about what it
	// was drawn with: a number that changes when the thing does. Asking counts as using it: what waits to load goes on loading, and
	// nothing the view needs is dropped as unused. Main thread, between render_system::begin_frame and render_frame.
	// Not module API, as frame_context.
	class view_content
	{
	public:
		virtual ~view_content() = default;

		// 0 while the geometry has no vertex array.
		virtual std::uint64_t geometry(const res::tag& geometry) = 0;
		// Of the pipeline that draws a camera which names `pipeline`; an empty tag: the project's default.
		virtual std::uint64_t pipeline(const res::tag& pipeline) = 0;
		// Of the files of every shader program.
		virtual std::uint64_t shader_files() const = 0;
	};
}
