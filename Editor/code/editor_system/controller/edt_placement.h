#pragma once
#include "edt_viewport_picker.h"
#include <snk/common/ds/ds_aabb3.hpp>
#include <entt/fwd.hpp>
#include <glm/glm.hpp>
#include <cstdint>
#include <optional>

namespace edt
{
	// How far in front of the camera a new node goes when the ray meets no surface.
	inline constexpr float k_placement_distance = 5.f;
	// A surface further than this is not where a person means to put a thing.
	inline constexpr float k_placement_reach = 50.f;
	// Kept between a surface and the origin of the node, so that a unit shape does not sink to its middle into it.
	inline constexpr float k_placement_clearance = 0.5f;

	// Where a new node goes: on the ray through `point.pixel`, short of the first surface it meets, else k_placement_distance
	// from the camera. Nothing when the camera or the pixel give no ray.
	[[nodiscard]] std::optional<glm::vec3> placement_position(entt::registry& world, const pick_point& point);

	// The world box of the meshes of the node `node_id` of the world's root and of everything below it, or nothing while none
	// of them is spawned with its geometry loaded.
	[[nodiscard]] std::optional<ds::aabb3> node_bounds(const entt::registry& world, std::uint64_t node_id);

	// A node at `position` with the box `bounds` that does not fit the image of `camera` (its pixel is not used) goes away
	// along the line from the eye to the middle of the box until it does. Nothing for one that already fits.
	[[nodiscard]] std::optional<glm::vec3> fitted_position(const ds::aabb3& bounds, const glm::vec3& position, const pick_point& camera);
}
