#pragma once
#include <snk/common/snk_api.h>
#include <glm/glm.hpp>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace scn
{
	enum class display_output : std::uint8_t { object, screen };

	// A rectangle of the main view: anchors as fractions of it (0..1), offsets in UI units (scn::ui_scale gives the pixels
	// of one); the origin is its top-left corner, y down.
	struct display_anchors
	{
		glm::vec2 min{ 0.f };
		glm::vec2 max{ 1.f };
		glm::vec2 offset_min{ 0.f };
		glm::vec2 offset_max{ 0.f };

		bool operator==(const display_anchors&) const = default;
	};

	// Shows what a camera of another world of the set draws into its texture (EPIC-85 section 3.1): on the mesh of this
	// entity, whose shared material does not change, or over the window's main view. Any number of displays may show one
	// camera, which draws once a frame.
	struct world_display
	{
		// The world's name in the set; empty: the embedded_world of this entity.
		std::string world;
		// Node ids from the root of that world to its camera; empty: its first camera that draws into a texture. An id the
		// data got wrong is desc::invalid_node_id: the path then finds no camera, not the first one.
		std::vector<std::uint64_t> camera;
		display_output output = display_output::object;
		// `screen`: a higher one lies over a lower one.
		std::int32_t z = 0;
		// `screen`: where it is; none: the whole main view.
		std::optional<display_anchors> anchors;
		// The part of the texture shown, {offset, scale} with the origin at the bottom left; none: the camera's viewport.
		std::optional<glm::vec4> uv_rect;

		bool operator==(const world_display&) const = default;
	};

	// Where a screen display with `anchors` is in a main view of `main_view_size` pixels: {left, top, width, height} in whole
	// pixels from its top left corner, y down; a rectangle turned inside out has no size. `scale`: the pixels of one UI unit.
	// The picture and the input take the same one.
	SNK_API glm::ivec4 display_rect(const display_anchors& anchors, const glm::ivec2& main_view_size, float scale);
}
