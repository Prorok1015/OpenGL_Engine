#pragma once
#include <snk/common/snk_api.h>
#include <snk/ecs/ecs_system.h>
#include <entt/entity/entity.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <string>

namespace scn
{
	enum class ui_pointer_kind : std::uint8_t { enter, leave, press, release, click };

	// What the pointer did to an element with a ui_capture, on the bus of its world. From "scn::ui_pointer". An element that becomes
	// disabled under the pointer hears the leave and the release it is owed, no click, and nothing more.
	struct ui_pointer_event
	{
		entt::entity element = entt::null;
		ui_pointer_kind kind = ui_pointer_kind::enter;
		// The pointer from the element's top-left corner, in UI units.
		glm::vec2 local{ 0.f };
	};

	// World ctx of a world that a screen display gives input, written by the input routing: the camera in whose viewport
	// pixels `inp::input_state` has the cursor, and whether the cursor is over what the display shows of it.
	struct display_cursor
	{
		entt::entity camera = entt::null;
		bool inside = false;
		// No button is down, or the one that is went down over this display: a press seen now is one.
		bool may_press = false;
	};

	// World ctx: the element that has the focus. One world of a set at a time: its base layer takes the whole keyboard.
	// "scn::ui_pointer" and the input routing take it away (Escape, a press elsewhere, the element or its display gone).
	struct ui_focus
	{
		entt::entity element = entt::null;
	};

	SNK_API std::string ui_pointer_event_json(const ui_pointer_event& event);

	// Registers "scn::ui_pointer" (pre_update, not in Edit): a world that reads its pointer events lists it next to
	// "scn::ui_layout". Only a world with a display_cursor has a pointer. It writes the ui_state of the elements too.
	SNK_API void init_ui_pointer_system(ecs::system_factory& factory);
}
