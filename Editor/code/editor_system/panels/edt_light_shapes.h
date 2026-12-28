#pragma once
#include <snk/scene/scn_spatial.h>
#include <glm/glm.hpp>
#include <optional>
#include <vector>

// The outlines and handles of a light in the Scene view, and what a handle's drag asks for (#2043). World space.
namespace edt::light_shapes
{
	using polyline = std::vector<glm::vec3>;

	inline constexpr float k_min_range = 0.01f;
	inline constexpr float k_max_range = 1000.f;
	inline constexpr float k_min_outer = 1.f;
	inline constexpr float k_max_angle = 89.f;

	// The three great circles of the sphere the light ends on.
	std::vector<polyline> sphere(glm::vec3 centre, float radius);
	// The rim at `range` along the surface of the cone and four edges to it.
	std::vector<polyline> cone(glm::vec3 apex, glm::vec3 direction, float range, float angle);
	std::vector<polyline> arrow(glm::vec3 from, glm::vec3 direction, float length);

	// The unit vector across `axis` that lies flattest to the eye; `fallback` when the eye looks along the axis.
	glm::vec3 side_of(glm::vec3 axis, glm::vec3 to_eye, glm::vec3 fallback);
	// The point of the cone's surface that the handle of `angle` sits on; a negative angle is on the far side.
	glm::vec3 cone_point(glm::vec3 apex, glm::vec3 direction, glm::vec3 side, float range, float angle);

	// Each answers nothing while the mouse ray says nothing (it runs along the plane or the axis): the value stays.
	std::optional<float> dragged_radius(const scn::ray& mouse, glm::vec3 centre, glm::vec3 view_normal);
	std::optional<float> dragged_range(const scn::ray& mouse, glm::vec3 apex, glm::vec3 direction);
	// Degrees from the axis, in the plane of the axis and `side`.
	std::optional<float> dragged_angle(const scn::ray& mouse, glm::vec3 apex, glm::vec3 direction, glm::vec3 side);
}
