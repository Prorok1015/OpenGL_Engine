#pragma once
#include <snk/common/mem_allocator.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <entt/entt.hpp>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory_resource>
#include <optional>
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

	// The ui_roots and the first camera in node order: depth first from the world's roots, children in their order. Only the
	// node tree counts: the editor's camera is a parentless entity in the same world. Frame temporary.
	struct ui_world_order
	{
		std::pmr::vector<entt::entity> roots{ ds::frame_allocator() };
		entt::entity camera = entt::null;
		// How many entities the walk saw: what a walk of the same tree has to hold at most.
		std::size_t nodes = 0;
	};
	ui_world_order walk_ui_world(entt::registry& reg);

	// The one ui_root the layout lays out; none without a camera or a positive finite size.
	struct ui_layout_base
	{
		entt::entity root = entt::null;
		glm::vec2 size{ 0.f };
	};
	std::optional<ui_layout_base> ui_layout_base_of(const entt::registry& reg, const ui_world_order& order);

	// The rectangle of UI units that `camera` draws into its whole viewport: its camera_pipeline.rect, else the layout.
	struct ui_view
	{
		glm::vec2 origin{ 0.f };
		glm::vec2 size{ 0.f };
	};
	ui_view ui_view_of(const entt::registry& reg, entt::entity camera, glm::vec2 root_size);

	// World ctx: there once "scn::ui_text_input" ran in the world.
	struct ui_text_ran {};

	// World ctx: the grids' rows, published by the layout with its own. There once "scn::ui_grid" ran in the world.
	struct ui_grid_rows
	{
		std::vector<std::string> rows;
		std::uint64_t generation = 0;
	};

	// Brings every ui_state of the world to these two elements (null: none), which are one and the same or not, and to its
	// ui_focus. An element whose state stays gives no signal.
	void write_ui_states(entt::registry& reg, entt::entity hovered, entt::entity pressed);

	// A hot reload wrote the values of the file into `rebuilt`: signals the ui_item of the elements they are in, each once, so
	// the game fills them again.
	void refill_ui_items(entt::registry& reg, std::span<const entt::entity> rebuilt);
}
