#pragma once
#include "scn_view_rows.h"
#include <snk/scene/scn_camera_component.hpp>
#include <entt/entity/entity.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <memory_resource>
#include <vector>

namespace rnd { class texture_manager; }

namespace scn
{
	class context_manager;
	class world_context;
}

namespace scn::detail
{
	class own_targets;

	// A camera with a texture target and a viewport, in a world that is extracted; also one of the window that is left out.
	struct texture_view
	{
		world_context* world = nullptr;
		entt::entity entity = entt::null;
		const camera_component* camera = nullptr;
		// Where it draws (own_targets); null for the window.
		const res::tag* target = nullptr;
		glm::ivec4 viewport{ 0 };
		std::uint32_t order = 0;
		bool drawn = true;
		// It gives linear light instead of a finished picture (mark_linear_outputs).
		bool linear_output = false;
	};

	// The texture views of the frame, in the order they are drawn, on the frame allocator. Asks for the targets that a texture
	// desc describes, leaves out the views that cannot be drawn into theirs, and says why in `rows`.
	std::pmr::vector<texture_view> collect_texture_views(context_manager& contexts, rnd::texture_manager& textures, const own_targets& targets,
		std::vector<view_row>& rows);

	bool is_left_out(const std::pmr::vector<texture_view>& views, const world_context& world, entt::entity camera);
}
