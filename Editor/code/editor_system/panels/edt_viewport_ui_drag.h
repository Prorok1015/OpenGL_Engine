#pragma once
#include "edt_ui_elements.h"
#include <entt/entity/entity.hpp>
#include <entt/fwd.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <vector>

namespace edt
{
	// What the panel sees this frame of a drag of the translate gizmo of UI elements.
	struct ui_drag_frame
	{
		entt::registry* world = nullptr;
		entt::entity primary = entt::null;
		bool locked = false;
		bool button_down = false;
		bool escape = false;
		// The UI point under the mouse; none while the mouse is nowhere or its ray misses the plane: the last move stays.
		std::optional<glm::vec2> point;
	};

	enum class ui_drag_axis
	{
		x,
		y,
		both,
	};

	// A drag of that gizmo from its press to its release. A world that was rebuilt or another one, another primary element and
	// a lock end it with the offsets it began with, as Esc does.
	class viewport_ui_drag
	{
	public:
		void begin(entt::registry& world, std::span<const entt::entity> selected, entt::entity primary, ui_drag_axis axis, glm::vec2 point);
		// On the release of a drag that moved something, `write` gets what to put in the file; when it says it wrote nothing,
		// the elements go back.
		void update(const ui_drag_frame& frame, const std::function<bool(std::span<const moved_element>)>& write);
		void cancel(entt::registry* world);
		bool active() const { return m_move.active(); }
		ui_drag_axis axis() const { return m_axis; }

	private:
		ui_move m_move;
		std::uint64_t m_world = 0;
		entt::entity m_primary = entt::null;
		ui_drag_axis m_axis = ui_drag_axis::both;
		glm::vec2 m_start{ 0.f };
	};
}
