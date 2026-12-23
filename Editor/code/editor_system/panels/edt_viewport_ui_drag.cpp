#include "edt_viewport_ui_drag.h"
#include "edt_registry_token.h"
#include <entt/entity/registry.hpp>
#include <utility>

void edt::viewport_ui_drag::begin(entt::registry& world, std::span<const entt::entity> selected, entt::entity primary,
	ui_drag_axis axis, glm::vec2 point)
{
	m_move.begin(world, selected);
	m_world = registry_token(world);
	m_primary = primary;
	m_axis = axis;
	m_start = point;
}

void edt::viewport_ui_drag::update(const ui_drag_frame& frame, const std::function<bool(std::span<const moved_element>)>& write)
{
	if (!active()) return;
	if (!frame.world || frame.locked || frame.escape || frame.primary != m_primary || registry_token(*frame.world) != m_world) {
		cancel(frame.world);
		return;
	}
	if (frame.point) {
		glm::vec2 delta = *frame.point - m_start;
		if (m_axis == ui_drag_axis::x) delta.y = 0.f;
		if (m_axis == ui_drag_axis::y) delta.x = 0.f;
		m_move.update(*frame.world, delta);
	}
	if (frame.button_down) return;
	ui_move released = std::exchange(m_move, {});
	// A write that is taken may rebuild the world, so it is not touched after one.
	const std::vector<moved_element> moved = released.changes(*frame.world);
	if (!moved.empty() && !write(moved)) released.cancel(*frame.world);
}

void edt::viewport_ui_drag::cancel(entt::registry* world)
{
	// The entities of another world say nothing about this one.
	if (world && active() && registry_token(*world) == m_world) {
		m_move.cancel(*world);
	}
	m_move = {};
}
