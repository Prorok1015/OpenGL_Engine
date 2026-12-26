#pragma once
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <optional>

namespace scn::detail
{
	// The view of a directional light over the part of a camera's view up to a distance (#2038).
	struct shadow_fit
	{
		// The turn of the light: it looks down its -z, +z is towards it.
		glm::mat4 view{ 1.f };
		// The middle of the covered sphere in the light's view.
		glm::vec3 centre{ 0.f };
		float radius = 0.f;
		// How far past the covered sphere, towards the light, a caster may pull the near plane: farther ones would spread the
		// depth so thin that no bias works.
		float pull = 0.f;

		// `highest` is the z, in the light's view, of what casts from nearest to the light: the near plane is pulled back
		// to it, so that a tree behind the camera keeps its shadow.
		glm::mat4 projection(float highest = std::numeric_limits<float>::lowest()) const
		{
			const float towards_light = std::clamp(highest, centre.z + radius, centre.z + radius + pull);
			return glm::ortho(centre.x - radius, centre.x + radius, centre.y - radius, centre.y + radius,
				-towards_light, -(centre.z - radius));
		}
	};

	// Nothing when there is nothing to cover or no direction.
	inline std::optional<shadow_fit> fit_shadow(const glm::mat4& camera_view, const glm::mat4& camera_projection,
		const glm::vec3& direction, float distance)
	{
		const float length = glm::length(direction);
		if (!(length > 0.f) || !std::isfinite(length) || !(distance > 0.f)) return std::nullopt;

		// Corners, middle and radius in the camera's own space, from the projection alone: where the camera stands and how it
		// is turned then cannot change the size of the map, so the edges of shadows do not creep.
		const glm::mat4 to_camera = glm::inverse(camera_projection);
		const auto unproject = [&to_camera](float x, float y, float z) {
			const glm::vec4 point = to_camera * glm::vec4{ x, y, z, 1.f };
			return glm::vec3{ point } / point.w;
		};
		glm::vec3 corners[8];
		int count = 0;
		for (const float x : { -1.f, 1.f }) {
			for (const float y : { -1.f, 1.f }) {
				// Along the edge from the near plane through a point halfway in clip space: a far plane at infinity has no point of
				// its own, the edge has.
				const glm::vec3 near_point = unproject(x, y, -1.f);
				const glm::vec3 inner = unproject(x, y, 0.f);
				const float near_depth = -near_point.z;
				const float inner_depth = -inner.z;
				if (!(distance > near_depth) || !(inner_depth > near_depth)) return std::nullopt;
				float reach = distance;
				const glm::vec4 far_clip = to_camera * glm::vec4{ x, y, 1.f, 1.f };
				if (std::abs(far_clip.w) > 1.0e-12f) {
					const float far_depth = -far_clip.z / far_clip.w;
					if (far_depth > near_depth) reach = (std::min)(reach, far_depth);
				}
				const glm::vec3 end = near_point + (inner - near_point) * ((reach - near_depth) / (inner_depth - near_depth));
				if (!std::isfinite(end.x) || !std::isfinite(end.y) || !std::isfinite(end.z)) return std::nullopt;
				corners[count++] = near_point;
				corners[count++] = end;
			}
		}

		glm::vec3 middle{ 0.f };
		for (const glm::vec3& corner : corners) middle += corner / 8.f;
		float radius = 0.f;
		for (const glm::vec3& corner : corners) radius = (std::max)(radius, glm::length(corner - middle));
		const glm::mat4 to_world = glm::inverse(camera_view);
		// A scaled camera; the rounding keeps the turn of an unscaled one out of the radius.
		radius *= std::round(glm::length(glm::vec3{ to_world[0] }) * 1024.f) / 1024.f;
		// The map is moved by up to half a texel to keep the texels in place: room for that.
		radius += radius / 256.f;
		radius = std::ceil(radius * 16.f) / 16.f;
		if (!(radius > 0.f) || !std::isfinite(radius)) return std::nullopt;

		const glm::vec3 along = direction / length;
		const glm::vec3 up = std::abs(along.y) > 0.99f ? glm::vec3{ 0.f, 0.f, 1.f } : glm::vec3{ 0.f, 1.f, 0.f };
		shadow_fit out;
		out.view = glm::lookAt(glm::vec3{ 0.f }, along, up);
		out.radius = radius;
		out.pull = 10.f * distance;
		out.centre = glm::vec3{ out.view * (to_world * glm::vec4{ middle, 1.f }) };
		return out;
	}
}
