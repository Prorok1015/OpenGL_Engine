#pragma once
#include <snk/common/snk_api.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/scene/ui/scn_ui_style.h>
#include <entt/fwd.hpp>
#include <glm/glm.hpp>
#include <optional>

// What the render extractor makes of a UI element (#1636): the numbers of its draw, without a registry.
namespace scn::ui_draw
{
	// The per-draw block of `image` over `size`, all but the texture and the clip rect. Borders wider than the element shrink
	// together on their axis, a negative one is 0. None for a size that is not positive or a number that is not finite.
	// `look` (it may be null) goes over the image's colour and uv_rect.
	SNK_API std::optional<rnd::per_draw_params> image_params(const ui_image& image, glm::vec2 size, const ui_state_look* look = nullptr);

	// The look of the node's ui_style in the states of its element now; null: the node's own.
	SNK_API const ui_state_look* look_of(const entt::registry& reg, entt::entity node);

	// The pixels of the view `clip` covers, as per_draw_params::clip_rect; an empty clip gives an empty rect. An edge falls
	// between the same pixels as the edge of a geometry there, so a scissor and a cut quad agree. In a view the clip is not
	// square to, the rect around it. None, no limit: a part of it is behind the camera.
	SNK_API std::optional<glm::ivec4> clip_pixels(const ui_clip_rect& clip, const glm::mat4& view_projection, const glm::ivec4& viewport);
}
