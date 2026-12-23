#include <snk/scene/ui/scn_ui_state.h>
#include <snk/scene/ui/scn_ui_style.h>
#include "scn_ui_rects.h"
#include <snk/scene/scn_model.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/scene/ui/scn_ui_pointer.h>
#include <entt/entt.hpp>

#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <string_view>
#include <vector>

namespace
{
	constexpr std::uint8_t bit(scn::ui_state_flag flag) { return static_cast<std::uint8_t>(flag); }

	entt::entity focused_element(const entt::registry& reg)
	{
		const auto* focus = reg.ctx().find<scn::ui_focus>();
		return focus && reg.valid(focus->element) && reg.all_of<scn::ui_capture>(focus->element) ? focus->element : entt::entity{ entt::null };
	}

	// A copy: whoever hears a signal of one may change the others.
	std::pmr::vector<entt::entity> elements_with_a_state(const entt::registry& reg)
	{
		std::pmr::vector<entt::entity> out(ds::frame_allocator());
		const auto states = reg.view<const scn::ui_state>();
		out.reserve(states.size());
		out.assign(states.begin(), states.end());
		return out;
	}

	void set_flags(entt::registry& reg, entt::entity element, std::uint8_t flags)
	{
		if (!reg.valid(element)) return;
		const auto* had = reg.try_get<scn::ui_state>(element);
		if (flags == 0) {
			if (had) reg.remove<scn::ui_state>(element);
		} else if (!had || had->flags != flags) {
			reg.emplace_or_replace<scn::ui_state>(element, scn::ui_state{ flags });
		}
	}
}

scn::ui_state scn::ui_states_of(const entt::registry& reg, entt::entity node)
{
	ui_state out;
	bool found = false;
	entt::entity at = node;
	for (std::size_t depth = 0; depth < detail::max_ui_depth && reg.valid(at); ++depth) {
		if (const auto* capture = reg.try_get<ui_capture>(at)) {
			if (capture->disabled) return { bit(ui_state_flag::disabled) };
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
	const entt::entity focused = focused_element(reg);
	const auto wanted = [&](entt::entity element) {
		return static_cast<std::uint8_t>((element == hovered ? bit(ui_state_flag::hovered) : 0u)
			| (element == pressed ? bit(ui_state_flag::pressed) : 0u) | (element == focused ? bit(ui_state_flag::focused) : 0u));
	};
	for (const entt::entity element : elements_with_a_state(reg)) set_flags(reg, element, wanted(element));
	for (const entt::entity element : { hovered, pressed, focused }) {
		if (element != entt::null) set_flags(reg, element, wanted(element));
	}
}

void scn::refresh_focused_state(entt::registry& reg)
{
	const entt::entity focused = focused_element(reg);
	for (const entt::entity element : elements_with_a_state(reg)) {
		const auto* state = reg.try_get<ui_state>(element);
		if (state && element != focused) set_flags(reg, element, static_cast<std::uint8_t>(state->flags & ~bit(ui_state_flag::focused)));
	}
	if (focused == entt::null) return;
	const auto* state = reg.try_get<ui_state>(focused);
	set_flags(reg, focused, static_cast<std::uint8_t>((state ? state->flags : 0u) | bit(ui_state_flag::focused)));
}

void scn::clear_ui_states(entt::registry& reg)
{
	for (const entt::entity element : elements_with_a_state(reg)) reg.remove<ui_state>(element);
}
