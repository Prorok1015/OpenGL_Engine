#pragma once
#include <cmath>
#include <cstddef>
#include <numbers>
#include <glm/glm.hpp>

// The uniform blocks of set 0, as the shaders declare them (core/res/shaders/snk_common.glsl).
namespace rnd
{
	struct global_params
	{
		glm::mat4 projection{};
		glm::mat4 view{};
		float time = 0;
		// Written by the renderer, whatever a pass puts here: 1 where the pass being drawn reads linear colours.
		float linear_view = 0;
		float pad0[2]{};
		glm::vec4 view_position{};
	};

	// matches std140 layout of block Matrices in core/res/shaders/snk_common.glsl
	static_assert(offsetof(global_params, projection) == 0);
	static_assert(offsetof(global_params, view) == 64);
	static_assert(offsetof(global_params, time) == 128);
	static_assert(offsetof(global_params, linear_view) == 132);
	static_assert(offsetof(global_params, view_position) == 144);
	static_assert(sizeof(global_params) == 160);

	// `time` of the shaders wraps to 0 after this period (#544): a float keeps a step of ~0.24 ms below it, and a
	// multiple of 2*pi keeps sin(k * time) and cos(k * time) of an integer k smooth across the wrap.
	inline constexpr double shader_time_period = 1024.0 * std::numbers::pi;

	// The `time` of global_params for the time of a world in seconds.
	inline float shader_time(double seconds)
	{
		return static_cast<float>(std::fmod(seconds, shader_time_period));
	}

	struct lights_params
	{
		static constexpr int MAX_LIGHT_COUNT = 12;

		struct directional_light
		{
			glm::vec4 direction;
			glm::vec4 diffuse;
			glm::vec4 ambient;
			glm::vec4 specular;
		};

		// A point or a spot light. The cone is clamp(cos * cone_scale + cone_offset, 0, 1) squared, of the angle to `direction`:
		// 1 all around for a point light.
		struct point_light
		{
			glm::vec3 position;
			float range;
			glm::vec3 color;
			float cone_offset;
			glm::vec3 direction;
			float cone_scale;
		};

		directional_light directional_lights[MAX_LIGHT_COUNT];
		point_light point_lights[MAX_LIGHT_COUNT];
		int dir_light_count = 0;
		int point_light_count = 0;
		int pad0[2]{};
		// The light of the sky on surfaces turned to +X, -X, +Y, -Y, +Z and -Z of the world.
		// w of the first: how strongly the sky is mirrored.
		glm::vec4 sky[6]{};
	};

	// matches std140 layout of block GlobalLights in core/res/shaders/snk_common.glsl
	static_assert(sizeof(lights_params::directional_light) == 64);
	static_assert(sizeof(lights_params::point_light) == 48);
	static_assert(offsetof(lights_params::directional_light, direction) == 0);
	static_assert(offsetof(lights_params::directional_light, diffuse) == 16);
	static_assert(offsetof(lights_params::directional_light, ambient) == 32);
	static_assert(offsetof(lights_params::directional_light, specular) == 48);
	static_assert(offsetof(lights_params::point_light, position) == 0);
	static_assert(offsetof(lights_params::point_light, range) == 12);
	static_assert(offsetof(lights_params::point_light, color) == 16);
	static_assert(offsetof(lights_params::point_light, cone_offset) == 28);
	static_assert(offsetof(lights_params::point_light, direction) == 32);
	static_assert(offsetof(lights_params::point_light, cone_scale) == 44);
	static_assert(offsetof(lights_params, directional_lights) == 0);
	static_assert(offsetof(lights_params, point_lights) == 768);
	static_assert(offsetof(lights_params, dir_light_count) == 1344);
	static_assert(offsetof(lights_params, point_light_count) == 1348);
	static_assert(offsetof(lights_params, sky) == 1360);
	static_assert(sizeof(lights_params) == 1456);
}
