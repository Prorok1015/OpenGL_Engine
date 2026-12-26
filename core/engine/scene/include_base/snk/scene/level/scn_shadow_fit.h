#pragma once
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>

namespace scn::detail
{
	// The side of the shadow map the matrix is fitted to: the pipeline's shadow target has this resolution.
	inline constexpr std::uint32_t k_shadow_resolution = 2048;

	// The view of a directional light over the part of a camera's view up to a distance (#2038).
	struct shadow_fit
	{
		// The turn of the light: it looks down its -z, +z is towards it.
		glm::mat4 view{ 1.f };
		// The middle of the covered sphere in the light's view, on a whole texel across.
		glm::vec3 centre{ 0.f };
		float radius = 0.f;

		// `highest` is the z, in the light's view, of what casts from nearest to the light: the near plane is pulled back
		// to it, so that a tree behind the camera keeps its shadow.
		glm::mat4 projection(float highest = std::numeric_limits<float>::lowest()) const
		{
			const float towards_light = (std::max)(highest, centre.z + radius);
			return glm::ortho(centre.x - radius, centre.x + radius, centre.y - radius, centre.y + radius,
				-towards_light, -(centre.z - radius));
		}
	};

	// Nothing when there is nothing to cover or no direction.
	inline std::optional<shadow_fit> fit_shadow(const glm::mat4& camera_view, const glm::mat4& camera_projection,
		const glm::vec3& direction, float distance, std::uint32_t resolution = k_shadow_resolution)
	{
		const float length = glm::length(direction);
		if (!(length > 0.f) || !std::isfinite(length) || !(distance > 0.f) || resolution == 0) return std::nullopt;

		const glm::mat4 to_world = glm::inverse(camera_projection * camera_view);
		const auto unproject = [&to_world](float x, float y, float z) {
			const glm::vec4 point = to_world * glm::vec4{ x, y, z, 1.f };
			return glm::vec3{ point } / point.w;
		};
		glm::vec3 corners[8];
		int count = 0;
		for (const float x : { -1.f, 1.f }) {
			for (const float y : { -1.f, 1.f }) {
				const glm::vec3 near_point = unproject(x, y, -1.f);
				const glm::vec3 far_point = unproject(x, y, 1.f);
				const float near_depth = -(camera_view * glm::vec4{ near_point, 1.f }).z;
				const float far_depth = -(camera_view * glm::vec4{ far_point, 1.f }).z;
				if (!(distance > near_depth) || !(far_depth > near_depth)) return std::nullopt;
				const float part = glm::clamp((distance - near_depth) / (far_depth - near_depth), 0.f, 1.f);
				corners[count++] = near_point;
				corners[count++] = glm::mix(near_point, far_point, part);
			}
		}

		glm::vec3 middle{ 0.f };
		for (const glm::vec3& corner : corners) middle += corner / 8.f;
		float radius = 0.f;
		for (const glm::vec3& corner : corners) radius = (std::max)(radius, glm::length(corner - middle));
		// A sphere keeps its size however the camera turns; the step keeps rounding from changing it.
		radius = std::ceil(radius * 16.f) / 16.f;
		if (!(radius > 0.f) || !std::isfinite(radius)) return std::nullopt;

		const glm::vec3 along = direction / length;
		const glm::vec3 up = std::abs(along.y) > 0.99f ? glm::vec3{ 0.f, 0.f, 1.f } : glm::vec3{ 0.f, 1.f, 0.f };
		shadow_fit out;
		out.view = glm::lookAt(glm::vec3{ 0.f }, along, up);
		out.radius = radius;
		out.centre = glm::vec3{ out.view * glm::vec4{ middle, 1.f } };
		// On whole texels, so the edges of shadows do not crawl as the camera moves.
		const float texel = 2.f * radius / static_cast<float>(resolution);
		out.centre.x = std::floor(out.centre.x / texel) * texel;
		out.centre.y = std::floor(out.centre.y / texel) * texel;
		return out;
	}
}
