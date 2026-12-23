#pragma once
#include <snk/scene/scn_spatial.h>
#include <snk/model_codec/res_tag.h>
#include <cstdint>
#include <optional>

namespace scn
{
	enum class camera_refresh : std::uint8_t { every_frame, on_request };

	// The rectangle of an orthographic view in world units, y down.
	struct ortho_rect
	{
		float left = 0.f;
		float right = 0.f;
		float top = 0.f;
		float bottom = 0.f;

		bool operator==(const ortho_rect&) const = default;
	};

	// How a camera's view is drawn (EPIC-85 section 3.4). A camera without it draws with the project's pipeline, every layer,
	// every frame. `refresh`, `rect` and `redraw` have no effect yet (#1626, step 5a).
	struct camera_pipeline
	{
		// A res:// pipeline desc; empty: the project's default.
		res::tag pipeline;
		// Of the draws alone: the sky and the lights stay.
		spatial_mask cull_mask = spatial_mask::all();
		camera_refresh refresh = camera_refresh::every_frame;
		// A request made at run time: never saved.
		bool redraw = false;
		std::optional<ortho_rect> rect;
	};
}
