#include "scn_screen_overlays.h"
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_display_fit.h>
#include <snk/scene/level/scn_display_resize.h>
#include <snk/scene/level/scn_main_view.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/level/scn_world_display.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/render/rnd_compiled_pipeline.h>
#include <snk/render/rnd_frame_context.h>
#include <snk/render/rnd_render_packet.hpp>

#include <algorithm>
#include <cstddef>
#include <format>
#include <string>

namespace
{
	using scn::detail::packet_camera;
	using scn::detail::shown_texture;

	const res::tag& output_of(const rnd::render_packet_t& packet)
	{
		return rnd::targets_backbuffer(packet.camera.color_targets) ? res::tag::null : packet.camera.color_targets[0];
	}

	// Why the pipeline lays no overlays over the view; empty when it does. A pass that a condition turns off counts: it was meant. One
	// switched off in the file does not.
	std::string why_no_overlays(const rnd::compiled_pipeline& pipeline, const rnd::render_packet_t& view)
	{
		const rnd::compiled_pipeline_pass* lost = nullptr;
		for (const rnd::compiled_pipeline_pass& pass : pipeline.passes) {
			if (pass.off_in_file || pass.pass.primitive != "composite" || pass.pass.source != rnd::pass_composite_source::overlays) continue;
			if ((pass.left_out & rnd::view_of(view)) == 0u) return {};
			lost = &pass;
		}
		return lost ? std::format("whose pass '{}', which lays the screen displays, is left out (see the problems of the pipeline)", lost->link_name)
			: std::string{ "which lays no screen displays: give it a pass \"engine://passes/overlays.pass.desc\"" };
	}

	rnd::view_overlay overlay_of(const shown_texture& shown, const glm::ivec2& main_view_size, float system_scale)
	{
		rnd::view_overlay out;
		out.texture = shown.texture;
		out.uv_rect = shown.uv_rect;
		out.z = shown.display->z;
		out.rect_px = scn::display_rect(shown.display->anchors.value_or(scn::display_anchors{}), main_view_size,
			scn::display_scale(shown.world->state().try_get<scn::display_fit>(shown.entity), static_cast<float>(main_view_size.y), system_scale));
		return out;
	}
}

void scn::detail::lay_screen_displays(context_manager& contexts, const rnd::frame_context& context, std::span<rnd::render_packet_t> packets,
	std::span<const packet_camera> cameras, const std::pmr::vector<shown_texture>& shown, std::vector<view_row>& rows)
{
	contexts.for_each_set([&](context_set& set) {
		const main_view main = find_main_view(set, context.backbuffer_size);
		std::size_t main_packet = packets.size();
		for (std::size_t i = 0; main.world && i < packets.size(); ++i) {
			if (cameras[i].world == main.world && cameras[i].entity == main.view.camera) main_packet = i;
		}
		if (main_packet < packets.size()) packets[main_packet].main_view = true;

		const auto is_ours = [&](const shown_texture& display) {
			return display.display->output == display_output::screen && display.set == &set;
		};
		const auto count = static_cast<std::size_t>(std::ranges::count_if(shown, is_ours));
		if (count == 0) return;
		if (main_packet == packets.size()) {
			// Without a viewport the window is closed or its panel hidden: nothing is wrong.
			if (has_window_camera(set)) return;
			for (const shown_texture& display : shown) {
				if (!is_ours(display)) continue;
				rows.push_back({ display.world, std::format("{}: no camera of its worlds draws into the window, so there is no view to lie over",
					display_text(*display.world, display.entity)) });
			}
			return;
		}

		std::size_t top = main_packet;
		for (std::size_t i = main_packet + 1; i < packets.size(); ++i) {
			if (cameras[i].set == &set && rnd::is_window_view(packets[i]) && output_of(packets[i]) == output_of(packets[main_packet])
				&& packets[i].camera.viewport == packets[main_packet].camera.viewport) {
				top = i;
			}
		}
		rnd::render_packet_t& packet = packets[top];
		packet.overlays.reserve(count);
		for (const shown_texture& display : shown) {
			// A display that shows nothing (its world still loads) leaves the picture as it is: a placeholder would hide the game.
			if (!is_ours(display) || !display.target) continue;
			if (*display.target == output_of(packet)) {
				rows.push_back({ display.world, std::format("{} shows nothing in {}: that camera draws into the same texture",
					display_text(*display.world, display.entity), camera_text(*cameras[top].world, cameras[top].entity)) });
				continue;
			}
			const rnd::view_overlay overlay = overlay_of(display, { main.view.viewport.z, main.view.viewport.w }, set.system_ui_scale());
			if (overlay.rect_px.z > 0 && overlay.rect_px.w > 0) packet.overlays.push_back(overlay);
		}
		const rnd::compiled_pipeline* pipeline = context.built_pipeline ? context.built_pipeline(packet.camera.pipeline) : nullptr;
		if (const std::string why = pipeline && !packet.overlays.empty() ? why_no_overlays(*pipeline, packet) : std::string{}; !why.empty()) {
			rows.push_back({ cameras[top].world, std::format("{} draws with the pipeline '{}', {}", camera_text(*cameras[top].world, cameras[top].entity),
				pipeline->source.view(), why) });
		}
	});
}
