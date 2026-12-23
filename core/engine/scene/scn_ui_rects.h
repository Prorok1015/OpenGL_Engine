#pragma once
#include <snk/scene/scn_model.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <entt/entt.hpp>
#include <cstddef>
#include <cstdint>
#include <format>
#include <span>
#include <string>
#include <vector>

// What the UI layout and the UI grid share. Not part of the engine's API.
namespace scn::detail
{
	// Children lists form a tree; a deeper or cyclic one stops here instead of a visited set per frame.
	inline constexpr std::size_t max_ui_depth = 64;

	inline ui_rect anchored_rect(const ui_rect& parent, const ui_anchor& anchor)
	{
		const glm::vec2 size = parent.max - parent.min;
		return { parent.min + size * anchor.min + anchor.offset_min, parent.min + size * anchor.max + anchor.offset_max };
	}

	inline std::string ui_node_name(const entt::registry& reg, entt::entity e)
	{
		if (const auto* named = reg.try_get<name_component>(e); named && !named->name.empty()) return named->name;
		return std::format("entity {}", entt::to_integral(e));
	}

	// World ctx: the grids' rows, published by the layout with its own.
	struct ui_grid_rows
	{
		std::vector<std::string> rows;
		std::uint64_t generation = 0;
	};

	// A hot reload wrote the values of the file into `rebuilt`: signals the ui_item of the elements they are in, each once, so
	// the game fills them again.
	void refill_ui_items(entt::registry& reg, std::span<const entt::entity> rebuilt);
}
