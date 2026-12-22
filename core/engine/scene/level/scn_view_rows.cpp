#include "scn_view_rows.h"
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_view_problems.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/scn_model.h>

#include <algorithm>
#include <format>
#include <utility>

std::string scn::detail::node_path_text(const entt::registry& reg, entt::entity node)
{
	// A parent loop is a broken world, not a reason to hang.
	constexpr int k_max_depth = 64;
	std::string path;
	for (int depth = 0; depth < k_max_depth && reg.valid(node); ++depth) {
		const auto* name = reg.try_get<name_component>(node);
		const auto* id = reg.try_get<node_id_component>(node);
		std::string part = name && !name->name.empty() ? name->name
			: id && !id->path.empty() ? std::format("#{}", id->path.back()) : std::string{ "?" };
		path = path.empty() ? std::move(part) : std::format("{}/{}", part, path);
		const auto* parent = reg.try_get<parent_component>(node);
		node = parent ? parent->parent : entt::null;
	}
	return path;
}

std::string scn::detail::camera_text(const world_context& world, entt::entity camera)
{
	return std::format("camera '{}' of world '{}'", node_path_text(world.state(), camera), world.get_name());
}

std::string scn::detail::display_text(const world_context& world, entt::entity display)
{
	return std::format("display '{}' of world '{}'", node_path_text(world.state(), display), world.get_name());
}

void scn::detail::publish_view_rows(context_manager& contexts, std::vector<view_row>& rows)
{
	contexts.for_each([&](world_context& world) {
		auto* known = world.state().ctx().find<view_problems>();
		const auto of_world = [&world](const view_row& row) { return row.world == &world; };
		if (!known && std::ranges::none_of(rows, of_world)) {
			return;
		}
		std::vector<std::string> now;
		for (view_row& row : rows) {
			if (of_world(row)) now.push_back(std::move(row.text));
		}
		if (!known) {
			known = &world.state().ctx().emplace<scn::view_problems>();
		}
		if (known->rows != now) {
			known->rows = std::move(now);
			++known->generation;
		}
	});
}
