#pragma once
#include <snk/common/snk_api.h>
#include <snk/scene/scn_spatial.h>
#include <snk/model_codec/res_tag.h>
#include <entt/entity/fwd.hpp>
#include <cmath>
#include <cstdint>
#include <optional>

namespace scn
{
	enum class camera_refresh : std::uint8_t { every_frame, on_request };

	// What an orthographic camera sees, in units from its place, y down: the point (x, y) of a UI lies at (x, -y, 0) of its
	// world. The viewport is filled whatever its aspect.
	struct ortho_rect
	{
		float left = 0.f;
		float right = 0.f;
		float top = 0.f;
		float bottom = 0.f;

		bool operator==(const ortho_rect&) const = default;
	};

	inline bool has_area(const ortho_rect& rect)
	{
		return std::isfinite(rect.left) && std::isfinite(rect.right) && std::isfinite(rect.top) && std::isfinite(rect.bottom)
			&& rect.left != rect.right && rect.top != rect.bottom;
	}

	// How a camera's view is drawn (EPIC-85 section 3.4). A camera without it draws with the project's pipeline, every layer,
	// every frame.
	//
	// on_request: a camera that draws into a texture draws only when something asks for it, and the texture keeps its picture
	// in between. The engine asks by itself when the camera, its target, or a material, texture, geometry, shader or pipeline
	// it was drawn with changes, and when a view it shows through a world_display is drawn. A change of the world is seen when
	// the component is made, patched, replaced or removed, when a node moves with a transform_updated, and when the UI layout or
	// a timeline writes. Whoever writes into a component in place calls request_redraw, and so does the owner of a material that
	// names another camera's target itself and of a shader that moves with the time. Cameras of one target
	// whose viewports overlap are layers of one picture and are drawn together. A camera of the window is drawn every frame.
	// In a frame that draws no camera of a layer, a pass of a module (add_render_pass) does not run for that layer.
	struct camera_pipeline
	{
		// A res:// pipeline desc; empty: the project's default.
		res::tag pipeline;
		// Of the draws alone: the sky and the lights stay.
		spatial_mask cull_mask = spatial_mask::all();
		camera_refresh refresh = camera_refresh::every_frame;
		// A request made at run time: never saved. Taken back when the camera is drawn, not while its target still loads.
		bool redraw = false;
		// In place of camera_component::ortho_size; a perspective camera ignores it.
		std::optional<ortho_rect> rect;
	};

	// Asks every camera of the world for a redraw.
	SNK_API void request_redraw(entt::registry& world);
}
