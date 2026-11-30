#pragma once
#include <cstdint>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace scn
{
	// What the timeline tracks of the pseudo-component "transform" wrote this frame (#1472, EPIC-83 section 6.4): the
	// channels whose bit is in `mask`. finish_transforms (scn_timeline_binding.h) builds local_transform from them and
	// clears the mask. Derived: never saved, a restore rebuilds it on the next frame a timeline plays.
	struct animated_trs
	{
		glm::vec3 position{ 0.0f };
		// The identity, built without relying on the order GLM gives the components of a constructor.
		glm::quat rotation = glm::quat_cast(glm::mat3(1.0f));
		glm::vec3 scale{ 1.0f };
		// The rotation the node last had where its matrix showed one: a matrix with an axis scaled to 0 holds none, and a
		// channel the timeline does not write is then taken from here.
		glm::quat held_rotation = glm::quat_cast(glm::mat3(1.0f));
		std::uint8_t mask = 0;
	};

	inline constexpr std::uint8_t k_trs_position = 1;
	inline constexpr std::uint8_t k_trs_rotation = 2;
	inline constexpr std::uint8_t k_trs_scale = 4;
	inline constexpr std::uint8_t k_trs_all = k_trs_position | k_trs_rotation | k_trs_scale;
}
