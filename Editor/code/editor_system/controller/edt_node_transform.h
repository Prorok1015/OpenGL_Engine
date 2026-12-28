#pragma once
#include <snk/common/eng_transform_3d.hpp>
#include <snk/scene/level/scn_prefab_desc.h>
#include <algorithm>
#include <cmath>

// Between the matrix of a live node and the numbers its file holds (#2129). Each part has its own measure of rounding
// noise: an edit must not fall under it, however large the position or small the scale.
namespace edt
{
	// A position is a column of the matrix, copied bit for bit: any difference is an edit, a millimetre far away too.
	inline bool same_position(const glm::vec3& a, const glm::vec3& b)
	{
		return a == b;
	}

	// Relative to the scale itself: an import's 0.001 is as exact as 1. A long turn by the gizmo drifts by some 1e-6.
	inline bool same_scale(const glm::vec3& a, const glm::vec3& b)
	{
		for (int i = 0; i < 3; ++i) {
			if (std::abs(a[i] - b[i]) > 1e-5f * (std::max)(std::abs(a[i]), std::abs(b[i]))) return false;
		}
		return true;
	}

	// q and -q are one orientation; the distance of two near ones is half the angle between them, in radians.
	inline bool same_orientation(const glm::quat& a, const glm::quat& b)
	{
		const float sign = glm::dot(a, b) < 0.f ? -1.f : 1.f;
		const glm::vec4 apart(a.x - sign * b.x, a.y - sign * b.y, a.z - sign * b.z, a.w - sign * b.w);
		return glm::length(apart) <= 1e-5f;
	}

	// Takes into the node the parts of `local` that are another placement than the node's; the rest keeps its numbers,
	// so a node nobody moved is saved as it was read.
	inline void take_placement(scn::prefab_desc::prefab_node& node, const glm::mat4& local)
	{
		for (int column = 0; column < 4; ++column) {
			if (glm::any(glm::isinf(local[column])) || glm::any(glm::isnan(local[column]))) return;
		}
		const glm::vec3 position{ local[3] };
		if (!same_position(node.position, position)) node.position = position;

		const glm::mat4 held = node.get_local_transform();
		const eng::transform3d was{ held };
		const eng::transform3d now{ local };
		const bool turned = !same_orientation(was.get_rotation(), now.get_rotation());
		const bool resized = !same_scale(was.get_scale(), now.get_scale());
		if (!turned && !resized) return;
		// A matrix may come apart into another pair than the node's own numbers (a negative scale): the two go together.
		const glm::quat own = glm::quat_cast(glm::yawPitchRoll(glm::radians(node.rotation.y), glm::radians(node.rotation.x),
			glm::radians(node.rotation.z)));
		const bool own_pair = same_scale(was.get_scale(), node.scale) && same_orientation(was.get_rotation(), own);
		// A flat matrix has no rotation to read, and no sign for its scale.
		const bool flat = glm::any(glm::equal(now.get_scale(), glm::vec3{ 0.f }));
		if (!flat && (turned || !own_pair)) node.rotation = now.get_angles_degrees();
		if (resized || (!flat && !own_pair)) node.scale = now.get_scale();
	}
}
