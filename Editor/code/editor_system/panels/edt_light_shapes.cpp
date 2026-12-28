#include "edt_light_shapes.h"
#include <glm/gtc/constants.hpp>
#include <algorithm>
#include <cmath>

namespace
{
	constexpr int k_segments = 48;
	constexpr float k_parallel = 1e-4f;

	edt::light_shapes::polyline circle(glm::vec3 centre, glm::vec3 x, glm::vec3 y, float radius)
	{
		edt::light_shapes::polyline out;
		out.reserve(k_segments + 1);
		for (int i = 0; i <= k_segments; ++i) {
			const float at = glm::two_pi<float>() * static_cast<float>(i) / k_segments;
			out.push_back(centre + radius * (std::cos(at) * x + std::sin(at) * y));
		}
		return out;
	}

	glm::vec3 any_across(glm::vec3 axis)
	{
		const glm::vec3 other = std::abs(axis.y) < 0.9f ? glm::vec3{ 0, 1, 0 } : glm::vec3{ 1, 0, 0 };
		return glm::normalize(glm::cross(axis, other));
	}

	std::optional<glm::vec3> on_plane(const scn::ray& mouse, glm::vec3 point, glm::vec3 normal)
	{
		const glm::vec3 direction = glm::normalize(mouse.direction);
		const float facing = glm::dot(direction, normal);
		if (std::abs(facing) < k_parallel) return std::nullopt;
		const float along = glm::dot(point - mouse.origin, normal) / facing;
		if (along < 0.f) return std::nullopt;
		return mouse.origin + direction * along;
	}
}

std::vector<edt::light_shapes::polyline> edt::light_shapes::sphere(glm::vec3 centre, float radius)
{
	const glm::vec3 x{ 1, 0, 0 }, y{ 0, 1, 0 }, z{ 0, 0, 1 };
	return { circle(centre, x, y, radius), circle(centre, y, z, radius), circle(centre, z, x, radius) };
}

std::vector<edt::light_shapes::polyline> edt::light_shapes::cone(glm::vec3 apex, glm::vec3 direction, float range, float angle)
{
	const glm::vec3 x = any_across(direction);
	const glm::vec3 y = glm::cross(direction, x);
	const float radians = glm::radians(angle);
	const glm::vec3 centre = apex + direction * (range * std::cos(radians));
	const float radius = range * std::sin(radians);
	std::vector<polyline> out{ circle(centre, x, y, radius) };
	for (const glm::vec3& across : { x, -x, y, -y }) out.push_back({ apex, centre + across * radius });
	return out;
}

std::vector<edt::light_shapes::polyline> edt::light_shapes::arrow(glm::vec3 from, glm::vec3 direction, float length)
{
	const glm::vec3 tip = from + direction * length;
	const glm::vec3 x = any_across(direction);
	const glm::vec3 back = tip - direction * (length * 0.2f);
	return { { from, tip }, { back + x * (length * 0.1f), tip, back - x * (length * 0.1f) } };
}

glm::vec3 edt::light_shapes::side_of(glm::vec3 axis, glm::vec3 to_eye, glm::vec3 fallback)
{
	const glm::vec3 across = glm::cross(axis, to_eye);
	if (glm::length(across) > k_parallel * glm::length(to_eye)) return glm::normalize(across);
	const glm::vec3 flat = fallback - axis * glm::dot(fallback, axis);
	return glm::length(flat) > k_parallel ? glm::normalize(flat) : any_across(axis);
}

glm::vec3 edt::light_shapes::cone_point(glm::vec3 apex, glm::vec3 direction, glm::vec3 side, float range, float angle)
{
	const float radians = glm::radians(angle);
	return apex + range * (std::cos(radians) * direction + std::sin(radians) * side);
}

std::optional<float> edt::light_shapes::dragged_radius(const scn::ray& mouse, glm::vec3 centre, glm::vec3 view_normal)
{
	const auto hit = on_plane(mouse, centre, view_normal);
	if (!hit) return std::nullopt;
	return std::clamp(glm::distance(*hit, centre), k_min_range, k_max_range);
}

std::optional<float> edt::light_shapes::dragged_range(const scn::ray& mouse, glm::vec3 apex, glm::vec3 direction)
{
	// The point of the axis nearest to the mouse ray.
	const glm::vec3 ray = glm::normalize(mouse.direction);
	const float together = glm::dot(ray, direction);
	const float denominator = 1.f - together * together;
	if (denominator < k_parallel) return std::nullopt;
	const glm::vec3 apart = apex - mouse.origin;
	const float along = (together * glm::dot(ray, apart) - glm::dot(direction, apart)) / denominator;
	return std::clamp(along, k_min_range, k_max_range);
}

std::optional<float> edt::light_shapes::dragged_angle(const scn::ray& mouse, glm::vec3 apex, glm::vec3 direction, glm::vec3 side)
{
	const auto hit = on_plane(mouse, apex, glm::normalize(glm::cross(direction, side)));
	if (!hit) return std::nullopt;
	const glm::vec3 from_apex = *hit - apex;
	const float degrees = glm::degrees(std::atan2(std::abs(glm::dot(from_apex, side)), glm::dot(from_apex, direction)));
	return std::clamp(degrees, 0.f, k_max_angle);
}
