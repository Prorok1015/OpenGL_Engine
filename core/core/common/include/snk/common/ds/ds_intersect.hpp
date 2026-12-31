#pragma once
#include "ds_aabb3.hpp"
#include <snk/common/engine_assert.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <optional>
#include <glm/glm.hpp>

// Pure intersection math: no ECS, no render, no allocation. Distances are in units of the ray's direction vector, so a
// unit direction gives world distances.
namespace ds {
	// 1/x, with +-inf for +-0 as IEEE gives it. No division ever has a zero divisor, even once a constant x is
	// inlined: MSVC Release folds 1.f / 0.f into C4723 (an error under /WX, #1350).
	inline float reciprocal(float x)
	{
		const float divisor = x != 0.f ? x : 1.f;
		return x != 0.f ? 1.f / divisor : std::copysign(std::numeric_limits<float>::infinity(), x);
	}

	// A ray with the reciprocal of its direction kept for the slab test (an axis the direction does not move along has an
	// infinite reciprocal, which ray_aabb never multiplies with: it checks the origin against that slab instead).
	struct ray3 final
	{
		glm::vec3 origin{ 0.f };
		glm::vec3 direction{ 0.f, 0.f, -1.f };
		glm::vec3 inv_direction{ std::numeric_limits<float>::infinity(), std::numeric_limits<float>::infinity(), -1.f };

		ray3() = default;
		ray3(const glm::vec3& from, const glm::vec3& dir)
			: origin(from), direction(dir), inv_direction(reciprocal(dir.x), reciprocal(dir.y), reciprocal(dir.z)) {}

		glm::vec3 at(float t) const { return origin + direction * t; }
	};

	// The distance at which the ray enters the box (0 when the origin is inside it), or nothing when it misses or enters
	// past `t_max`. Touching a face or an edge is a hit.
	inline std::optional<float> ray_aabb(const ray3& ray, const aabb3& box, float t_max = std::numeric_limits<float>::infinity())
	{
		ASSERT_MSG(!std::isnan(ray.origin.x + ray.origin.y + ray.origin.z + ray.direction.x + ray.direction.y + ray.direction.z),
			"ray_aabb: the ray has a NaN origin or direction");
		if (box.empty()) return std::nullopt;
		float t_near = 0.f;
		float t_far = t_max;
		for (int axis = 0; axis < 3; ++axis) {
			if (!std::isfinite(ray.inv_direction[axis])) {
				// The ray does not move along this axis: it is inside the slab everywhere or nowhere (touching a face counts).
				if (ray.origin[axis] < box.min[axis] || ray.origin[axis] > box.max[axis]) return std::nullopt;
				continue;
			}
			const float t1 = (box.min[axis] - ray.origin[axis]) * ray.inv_direction[axis];
			const float t2 = (box.max[axis] - ray.origin[axis]) * ray.inv_direction[axis];
			t_near = std::max(t_near, std::min(t1, t2));
			t_far = std::min(t_far, std::max(t1, t2));
		}
		// Rounding must not lose a ray that touches the box: then it would miss what lies there.
		constexpr float k_slack = 1.f + 4.f * std::numeric_limits<float>::epsilon();
		if (t_near > t_far * k_slack) return std::nullopt;
		return t_near;
	}

	struct triangle_hit final
	{
		float t = 0.f;
		// Barycentric coordinates of the hit: point = (1 - u - v) * a + u * b + v * c.
		float u = 0.f;
		float v = 0.f;
		// The ray met the triangle from behind (a counter-clockwise triangle's front is the side its normal b-a x c-a points to).
		bool back_face = false;
	};

	// Woop, Benthin, Wald, "Watertight Ray/Triangle Intersection": the corners are sheared so that the ray runs along an axis, and
	// the sides of the three edges are taken there. An edge two triangles share gives each of them the same number with the other
	// sign, so a ray at an edge or a corner of a closed mesh hits one of them and never slips between. The products of floats are
	// exact in double; in float they round, and two triangles could both miss.
	// A ray parallel to the triangle's plane misses. `cull_back_faces`: a hit from behind is no hit.
	inline std::optional<triangle_hit> ray_triangle(const glm::vec3& origin, const glm::vec3& direction, const glm::vec3& a,
		const glm::vec3& b, const glm::vec3& c, bool cull_back_faces = false, float t_max = std::numeric_limits<float>::infinity())
	{
		// Relative: sin of the angle between the ray and the triangle's plane, so the size of the triangle and of the direction
		// vector do not decide what counts as parallel.
		constexpr float k_parallel = 1e-7f;
		const glm::vec3 size = glm::abs(direction);
		const int z = size.x > size.y ? (size.x > size.z ? 0 : 2) : (size.y > size.z ? 1 : 2);
		if (!(size[z] > 0.f)) return std::nullopt;
		// Neither divisor below is 0 past its check; they say so themselves for MSVC, which folds a constant zero into C4723 (#1350).
		const float along = direction[z] != 0.f ? direction[z] : 1.f;
		const int x = (z + 1) % 3;
		const int y = (z + 2) % 3;
		const float shear_x = direction[x] / along;
		const float shear_y = direction[y] / along;
		const glm::vec3 to_a = a - origin;
		const glm::vec3 to_b = b - origin;
		const glm::vec3 to_c = c - origin;
		// In double and then a float, for a corner to land on the same place in every triangle: a compiler that fuses a
		// multiplication and a subtraction does it in some of these lines and not in others.
		const auto shear = [](float value, float slope, float depth) -> double {
			return static_cast<float>(static_cast<double>(value) - static_cast<double>(slope) * static_cast<double>(depth));
		};
		const double ax = shear(to_a[x], shear_x, to_a[z]);
		const double ay = shear(to_a[y], shear_y, to_a[z]);
		const double bx = shear(to_b[x], shear_x, to_b[z]);
		const double by = shear(to_b[y], shear_y, to_b[z]);
		const double cx = shear(to_c[x], shear_x, to_c[z]);
		const double cy = shear(to_c[y], shear_y, to_c[z]);
		// The weights of the corners, times det.
		const double wa = cx * by - cy * bx;
		const double wb = ax * cy - ay * cx;
		const double wc = bx * ay - by * ax;
		if ((wa < 0. || wb < 0. || wc < 0.) && (wa > 0. || wb > 0. || wc > 0.)) return std::nullopt;
		const double det = wa + wb + wc;
		const bool back_face = (det > 0.) == (along < 0.f);
		if (cull_back_faces && back_face) return std::nullopt;
		const glm::vec3 edge1 = b - a;
		const glm::vec3 edge2 = c - a;
		const float limit = k_parallel * glm::length(edge1) * glm::length(glm::cross(direction, edge2));
		if (!(std::abs(det * along) > limit)) return std::nullopt;
		const double divisor = det != 0. ? det : 1.;
		// A float before it is compared: a caller hands the t of one hit in as the t_max of the next question.
		const float t = static_cast<float>((wa * to_a[z] + wb * to_b[z] + wc * to_c[z]) / (divisor * along));
		if (!(t >= 0.f && t <= t_max)) return std::nullopt;
		return triangle_hit{ t, static_cast<float>(wb / divisor), static_cast<float>(wc / divisor), back_face };
	}

	// Six planes with normals pointing in; a point is inside when dot(normal, point) + d >= 0 for all of them.
	struct frustum final
	{
		std::array<glm::vec4, 6> planes{};
	};

	// The planes of a view-projection matrix (glm, OpenGL clip space: -w <= x, y, z <= w).
	inline frustum frustum_from(const glm::mat4& view_projection)
	{
		const auto row = [&view_projection](int i) {
			return glm::vec4(view_projection[0][i], view_projection[1][i], view_projection[2][i], view_projection[3][i]);
		};
		frustum out;
		out.planes = { row(3) + row(0), row(3) - row(0), row(3) + row(1), row(3) - row(1), row(3) + row(2), row(3) - row(2) };
		for (glm::vec4& plane : out.planes) {
			const float length = glm::length(glm::vec3(plane));
			if (length > 0.f) plane /= length;
		}
		return out;
	}

	enum class frustum_test : unsigned char { outside, intersects, inside };

	inline frustum_test test_frustum(const frustum& view, const aabb3& box)
	{
		if (box.empty()) return frustum_test::outside;
		bool fully_inside = true;
		for (const glm::vec4& plane : view.planes) {
			const glm::vec3 normal{ plane };
			// The corner furthest along the normal and the one furthest against it.
			const glm::vec3 positive{ normal.x >= 0.f ? box.max.x : box.min.x, normal.y >= 0.f ? box.max.y : box.min.y,
				normal.z >= 0.f ? box.max.z : box.min.z };
			const glm::vec3 negative{ normal.x >= 0.f ? box.min.x : box.max.x, normal.y >= 0.f ? box.min.y : box.max.y,
				normal.z >= 0.f ? box.min.z : box.max.z };
			if (glm::dot(normal, positive) + plane.w < 0.f) return frustum_test::outside;
			if (glm::dot(normal, negative) + plane.w < 0.f) fully_inside = false;
		}
		return fully_inside ? frustum_test::inside : frustum_test::intersects;
	}
}
