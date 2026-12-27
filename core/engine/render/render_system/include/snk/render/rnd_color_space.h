#pragma once
#include <snk/render/rnd_gpu_blocks.h>
#include <glm/glm.hpp>
#include <glm/gtc/color_space.hpp>

// Colours are written in files as the screen has them (sRGB). A view of a pipeline whose color is linear computes light in
// linear numbers, so what it reads is decoded on the way (#2042, EPIC-86 section 7).
namespace rnd
{
	// Past 1 the curve goes on: a light of 1.6 is about 2.9. Below 0 is 0.
	inline glm::vec3 linear_of(const glm::vec3& color)
	{
		const glm::vec3 linear = glm::convertSRGBToLinear(glm::max(color, glm::vec3{ 0.f }));
		// The power gives 0.99999988 for 1.
		return glm::mix(linear, glm::vec3{ 1.f }, glm::equal(color, glm::vec3{ 1.f }));
	}

	// The alpha is no colour.
	inline glm::vec4 linear_of(const glm::vec4& color)
	{
		return glm::vec4{ linear_of(glm::vec3{ color }), color.w };
	}

	inline lights_params linear_of(lights_params lights)
	{
		for (int i = 0; i < lights.dir_light_count; ++i) {
			auto& light = lights.directional_lights[i];
			light.diffuse = linear_of(light.diffuse);
			light.ambient = linear_of(light.ambient);
			light.specular = linear_of(light.specular);
		}
		return lights;
	}
}
