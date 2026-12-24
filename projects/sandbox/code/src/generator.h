#pragma once
// The picture generator level (res/levels/generator.desc, #1825): how a game asks a slow service for a picture and shows what
// came of it. The service is a test one, on this machine and without a network; a real one takes its place behind
// picture_generator (../../README.md).

#include <snk/common/ds/ds_task_system.hpp>
#include <snk/ecs/ecs_system.h>
#include <glm/vec2.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <vector>

namespace gs { class module_context; }

namespace sandbox
{
	inline constexpr const char* k_generator_system = "sandbox::generator";

	struct picture_request
	{
		std::uint32_t seed = 0;
		// The switch on the screen: the service refuses, so the failure can be shown at will.
		bool refuse = false;
	};

	struct picture
	{
		glm::ivec2 size{ 0 };
		// RGBA8, the top row first.
		std::vector<std::uint8_t> rgba;
	};

	// Runs on a worker: no registry, no engine calls. Reports its progress, honours the stop of the task (Stop of Play waits for
	// it) and throws what the player is told when there is no picture.
	using picture_generator = std::function<picture(const picture_request&, ds::task_context&)>;

	// The test service: a pattern made from the seed, the same one for the same seed. `answer_time`: how long it takes to answer.
	picture draw_test_picture(const picture_request& request, ds::task_context& task, std::chrono::milliseconds answer_time);

	// Register under k_generator_system. `context` must outlive the systems of `factory` (a layer's do not outlive the module).
	void register_generator_system(ecs::system_factory& factory, gs::module_context& context, picture_generator generator);
}
