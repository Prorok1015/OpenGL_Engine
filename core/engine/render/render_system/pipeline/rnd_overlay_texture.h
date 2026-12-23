#pragma once
#include <snk/render/rnd_render_context.h>
#include <snk/render/rnd_render_packet.hpp>

namespace rnd
{
	// The texture `overlay` is drawn with over the view of `packet`; null for one that is not drawn: without a rectangle or a
	// texture, or with the very texture the view draws into, which reads as nothing defined.
	inline driver::texture_handle overlay_texture(const render_context& context, const render_packet_t& packet, const view_overlay& overlay)
	{
		if (!overlay.texture.is_valid() || overlay.rect_px.z < 1 || overlay.rect_px.w < 1) {
			return {};
		}
		const driver::texture_handle texture = context.texture(overlay.texture);
		const auto& targets = packet.camera.color_targets;
		return !targets_backbuffer(targets) && texture == context.find_texture(targets[0]) ? driver::texture_handle{} : texture;
	}
}
