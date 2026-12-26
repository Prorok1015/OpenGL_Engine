#pragma once
#include <glm/glm.hpp>

namespace scn
{
	// The direction of a light as the world has it: `direction` of its node, turned as the node and its parents are. The
	// size of the scale does not count, a mirroring does: the light of a mirrored node is mirrored as its meshes are. A node
	// squeezed flat gives no turn, the direction stays as it is.
	inline glm::vec4 light_direction_in_world(const glm::vec4& direction, const glm::mat4& node_world)
	{
		glm::mat3 turn{ node_world };
		for (int axis = 0; axis < 3; ++axis) {
			const float length = glm::length(turn[axis]);
			if (!(length > 0.f)) return direction;
			turn[axis] /= length;
		}
		return glm::vec4(turn * glm::vec3(direction), direction.w);
	}
}
