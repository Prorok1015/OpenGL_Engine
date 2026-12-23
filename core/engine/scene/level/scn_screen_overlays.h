#pragma once
#include "scn_shown_textures.h"
#include "scn_view_rows.h"
#include <entt/entity/entity.hpp>
#include <glm/glm.hpp>
#include <memory_resource>
#include <span>
#include <vector>

namespace rnd
{
	struct frame_context;
	struct render_packet_t;
}

namespace scn
{
	class context_manager;
	class context_set;
	class world_context;
}

namespace scn::detail
{
	// The camera a packet was made from.
	struct packet_camera
	{
		const context_set* set = nullptr;
		const world_context* world = nullptr;
		entt::entity entity = entt::null;
		int layer = 0;
	};

	// Marks the main view of each set and lays the set's displays{screen} over its picture: laid out by the main view, put on the
	// last view of the set with the same output and viewport, so no layer of that picture covers them. `packets` in the order they
	// are drawn, `cameras` their cameras.
	void lay_screen_displays(context_manager& contexts, const rnd::frame_context& context, std::span<rnd::render_packet_t> packets,
		std::span<const packet_camera> cameras, const std::pmr::vector<shown_texture>& shown, std::vector<view_row>& rows);
}
