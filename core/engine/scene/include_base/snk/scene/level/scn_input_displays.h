#pragma once
#include <snk/model_codec/res_tag.h>
#include <entt/entity/entity.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <functional>
#include <memory_resource>
#include <optional>
#include <vector>

namespace scn
{
	class context_set;
	class world_context;

	// The extent of a texture a target desc describes; none while it is not known, or for a target the size of its view.
	using target_size_fn = std::function<std::optional<glm::ivec2>(const res::tag&)>;

	// A screen display with a display_input: how a point of the main view becomes one of the shown camera's viewport.
	struct input_display
	{
		world_context* world = nullptr;
		const world_context* holder = nullptr;
		entt::entity entity = entt::null;
		entt::entity camera = entt::null;
		// In the main view, {left, top, width, height}: display_rect.
		glm::ivec4 rect{ 0 };
		glm::ivec2 viewport{ 0 };
		// The viewport pixel at the display's top left corner and the pixels its width and height span.
		glm::vec2 origin{ 0.f };
		glm::vec2 extent{ 0.f };
		std::int32_t z = 0;
		// display_input_mode::pointer: the world gets the cursor. Otherwise the display is here for modal_to_world alone.
		bool pointer = false;
		bool modal = false;
	};

	// The displays of the set that take input, the bottom one first, in the order their overlays are laid (#1634).
	void collect_input_displays(context_set& set, const glm::ivec2& main_view_size, const target_size_fn& target_size,
		std::pmr::vector<input_display>& out);
}
