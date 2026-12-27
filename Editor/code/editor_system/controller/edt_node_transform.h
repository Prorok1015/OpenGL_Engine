#pragma once
#include <snk/common/eng_transform_3d.hpp>
#include <snk/scene/level/scn_prefab_desc.h>
#include <glm/gtx/euler_angles.hpp>
#include <algorithm>
#include <cmath>

// Between the matrix of a live node and the numbers its file holds (#2129).
namespace edt
{
	// A matrix taken apart and put together again differs by this much.
	inline constexpr float k_transform_noise = 1e-5f;

	// A node's matrix is built as yawPitchRoll(y, x, z): the angles come out in that order, which is not the one of
	// eng::transform3d::get_angles_degrees.
	inline glm::vec3 node_angles_degrees(const glm::quat& rotation)
	{
		float yaw = 0.f, pitch = 0.f, roll = 0.f;
		glm::extractEulerAngleYXZ(glm::toMat4(rotation), yaw, pitch, roll);
		return glm::degrees(glm::vec3(pitch, yaw, roll));
	}

	inline bool within_noise(float a, float b)
	{
		return std::abs(a - b) <= k_transform_noise * (std::max)(1.f, std::abs(a));
	}

	inline bool within_noise(const glm::vec3& a, const glm::vec3& b)
	{
		return within_noise(a.x, b.x) && within_noise(a.y, b.y) && within_noise(a.z, b.z);
	}

	inline bool within_noise(const glm::mat4& a, const glm::mat4& b)
	{
		for (int column = 0; column < 4; ++column) {
			for (int row = 0; row < 4; ++row) {
				if (!within_noise(a[column][row], b[column][row])) return false;
			}
		}
		return true;
	}

	// Takes into the node the parts of `local` that are another placement than the node's; the rest keeps its numbers,
	// so a node nobody moved is saved as it was read.
	inline void take_placement(scn::prefab_desc::prefab_node& node, const glm::mat4& local)
	{
		const glm::mat4 held = node.get_local_transform();
		if (within_noise(held, local)) return;
		const eng::transform3d was{ held };
		const eng::transform3d now{ local };
		if (!within_noise(was.get_pos(), now.get_pos())) node.position = now.get_pos();
		if (!within_noise(glm::toMat4(was.get_rotation()), glm::toMat4(now.get_rotation()))) node.rotation = node_angles_degrees(now.get_rotation());
		if (!within_noise(was.get_scale(), now.get_scale())) node.scale = now.get_scale();
	}
}
