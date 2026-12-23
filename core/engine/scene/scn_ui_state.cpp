#include <snk/scene/ui/scn_ui_state.h>
#include <snk/scene/ui/scn_ui_style.h>
#include "scn_ui_rects.h"
#include <snk/scene/scn_model.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <entt/entt.hpp>

#include <cstddef>
#include <memory_resource>
#include <string_view>
#include <vector>

scn::ui_state scn::ui_states_of(const entt::registry& reg, entt::entity node)
{
	ui_state out;
	bool found = false;
	entt::entity at = node;
	for (std::size_t depth = 0; depth < detail::max_ui_depth && reg.valid(at); ++depth) {
		if (const auto* capture = reg.try_get<ui_capture>(at)) {
			if (capture->disabled) return { static_cast<std::uint8_t>(ui_state_flag::disabled) };
			if (!found) {
				found = true;
				if (const auto* own = reg.try_get<ui_state>(at)) out = *own;
			}
		}
		const auto* parent = reg.try_get<parent_component>(at);
		if (!parent) break;
		at = parent->parent;
	}
	return out;
}

void scn::assemble_ui_style(entt::registry& reg, entt::entity e, const ui_style_desc& desc, std::string_view)
{
	reg.emplace_or_replace<ui_style>(e, ui_style{ .disabled = desc.disabled, .pressed = desc.pressed, .hovered = desc.hovered,
		.focused = desc.focused });
}

void scn::detail::write_ui_states(entt::registry& reg, entt::entity hovered, entt::entity pressed)
{
	const auto states = reg.view<const ui_state>();
	std::pmr::vector<entt::entity> over(ds::frame_allocator());
	over.reserve(states.size());
	for (const entt::entity element : states) {
		if (element != hovered && element != pressed) over.push_back(element);
	}
	for (const entt::entity element : over) reg.remove<ui_state>(element);

	const auto write = [&](entt::entity element) {
		if (element == entt::null) return;
		ui_state now;
		if (element == hovered) now.flags |= static_cast<std::uint8_t>(ui_state_flag::hovered);
		if (element == pressed) now.flags |= static_cast<std::uint8_t>(ui_state_flag::pressed);
		if (const auto* had = reg.try_get<ui_state>(element); !had || *had != now) reg.emplace_or_replace<ui_state>(element, now);
	};
	write(hovered);
	if (pressed != hovered) write(pressed);
}
