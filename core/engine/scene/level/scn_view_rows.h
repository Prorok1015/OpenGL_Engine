#pragma once
#include <entt/entity/registry.hpp>
#include <string>
#include <vector>

namespace scn
{
	class context_manager;
	class world_context;
}

namespace scn::detail
{
	// A row of a world's view_problems, before it is written there.
	struct view_row
	{
		const world_context* world = nullptr;
		std::string text;
	};

	// The names from the root of the world to the node, "monitor/screen/camera"; a node without a name is its id.
	std::string node_path_text(const entt::registry& reg, entt::entity node);
	std::string camera_text(const world_context& world, entt::entity camera);
	std::string display_text(const world_context& world, entt::entity display);

	// Makes the rows those of the worlds' view_problems; a world that never had one gets no view_problems.
	void publish_view_rows(context_manager& contexts, std::vector<view_row>& rows);
}
