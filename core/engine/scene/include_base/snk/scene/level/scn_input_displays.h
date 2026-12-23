#pragma once
#include <snk/model_codec/res_tag.h>
#include <snk/common/snk_api.h>
#include <snk/input/inp_events.hpp>
#include <snk/scene/scn_model.h>
#include <entt/entity/entity.hpp>
#include <glm/glm.hpp>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <memory_resource>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace rnd
{
	class geometry_desc;
}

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
		// display_output::object: on the mesh of the entity; where the cursor is comes from a ray (pick_surface).
		bool surface = false;
	};

	// World ctx: the keys the world held when it lost the focus; they stay unseen by it until they are let go.
	struct dropped_keys
	{
		std::bitset<static_cast<std::size_t>(core::inp::KEYBOARD_BUTTONS::COUNT)> keys;
	};

	// The triangle a button was pressed on, as read then: a held pointer goes on over its plane.
	struct surface_point
	{
		entt::entity entity = entt::null;
		// The camera of the window whose ray it was, in the holder world.
		entt::entity camera = entt::null;
		std::weak_ptr<const rnd::geometry_desc> geometry;
		mesh_view view{};
		glm::vec3 corners[3]{};
		glm::vec2 uv[3]{};
		// Where on the mesh the ray met it.
		glm::vec2 at_uv{ 0.f };
	};

	struct surface_hit
	{
		input_display display;
		// In the viewport pixels of the display's camera.
		glm::vec2 at{ 0.f };
		surface_point surface;
	};

	// The clickable display{object} under `point`: a ray from each camera of the window whose viewport holds it, the upper
	// layer first, until one hits something. `point` and `main_viewport` count from the bottom of the window. A mesh without
	// a uv gives a problem row and nothing.
	SNK_API std::optional<surface_hit> pick_surface(context_set& set, std::span<const input_display> displays, glm::vec2 point,
		const glm::ivec4& main_viewport, const target_size_fn& target_size);

	// Keeps the triangle of a press with its world.
	SNK_API void hold_surface(world_context& holder, const surface_point& surface);

	// Where the held pointer of the display of `entity` is now; none when the display, its world or its triangle is gone.
	SNK_API std::optional<surface_hit> follow_surface(context_set& set, std::span<const input_display> displays, const world_context& holder,
		entt::entity entity, glm::vec2 point, const glm::ivec4& main_viewport, const target_size_fn& target_size);

	// `at`, a viewport pixel of `camera`, as a viewport pixel of the camera the layout writes its capture regions for.
	SNK_API glm::vec2 to_layout_pixels(world_context& world, entt::entity camera, glm::vec2 at);

	// World ctx of a display's world: why its displays give no pointer. The extractor shows them with the view rows.
	struct display_input_problems
	{
		std::vector<std::string> rows;
		// The entities `rows` tells of, so that a warm frame writes no text again.
		std::vector<entt::entity> without_uv;
	};

	// At most how many displays collect_input_displays gives.
	SNK_API std::size_t count_input_displays(context_set& set);

	// The displays of the set that take input, the bottom one first, in the order their overlays are laid (#1634).
	SNK_API void collect_input_displays(context_set& set, const glm::ivec2& main_view_size, const target_size_fn& target_size,
		std::pmr::vector<input_display>& out);
}
