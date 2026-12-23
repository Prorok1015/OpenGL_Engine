#pragma once
#include <snk/common/snk_api.h>
#include <entt/entity/entity.hpp>
#include <entt/entity/fwd.hpp>
#include <cstdint>

namespace scn
{
	enum class ui_state_flag : std::uint8_t
	{
		hovered = 1u << 0,
		// From the press the element heard to its release, wherever the pointer is meanwhile.
		pressed = 1u << 1,
		// Only in what ui_states_of() gives: the element's or an ancestor's ui_capture::disabled.
		disabled = 1u << 7,
	};

	// What the pointer does to an element with a ui_capture now (#1786). Written by "scn::ui_pointer" with the events it sends and
	// only when it changes; an element in no state has none. Derived, never saved.
	struct ui_state
	{
		std::uint8_t flags = 0;

		bool has(ui_state_flag flag) const { return (flags & static_cast<std::uint8_t>(flag)) != 0; }

		bool operator==(const ui_state&) const = default;
	};

	// The states a node is shown in: those of the nearest element with a ui_capture from the node up, so the label in a button has
	// the button's, and `disabled` when that element or one above it is. A disabled one has no other state. Allocates nothing.
	SNK_API ui_state ui_states_of(const entt::registry& reg, entt::entity node);
}
