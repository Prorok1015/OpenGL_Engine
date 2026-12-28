#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <memory_resource>
#include <glm/vec3.hpp>
#include <glm/vec4.hpp>
#include <snk/driver/rnd_handle.h>
#include <snk/render/rnd_color_space.h>
#include <snk/render/rnd_gpu_blocks.h>
#include <snk/common/mem_allocator.h>

// rnd_light_data.hpp
// Transport-layer light data for frame_context.
// Lives in CPU memory, is populated by light extractors from ECS,
// and consumed by render passes to upload into GPU uniform buffers.

namespace rnd {

	// Per-frame aggregated light data extracted from ECS.
	// Stored in frame_context via:
	//   context.data.construct<rnd::scene_lights_t>(...)
	struct scene_lights_t {
		struct directional_light_t {
			glm::vec4 direction;
			glm::vec4 diffuse;
			glm::vec4 ambient;
			glm::vec4 specular;
		};

		// A point or a spot light, as lights_params::point_light has it.
		struct point_light_t {
			glm::vec3 position{ 0.f };
			float range = 0.f;
			glm::vec3 color{ 0.f };
			float cone_offset = 1.f;
			glm::vec3 direction{ 0.f, 0.f, -1.f };
			float cone_scale = 0.f;
			// Apart from the colour: it is no colour, a linear view does not decode it.
			float intensity = 1.f;
		};

		std::pmr::vector<directional_light_t> directional{ds::frame_allocator()};
		// Those that light what the packet's camera sees.
		std::pmr::vector<point_light_t> points{ds::frame_allocator()};

		// The sky's light on surfaces turned to +X, -X, +Y, -Y, +Z and -Z of the world.
		std::array<glm::vec3, 6> sky{};
		// Apart from the colours, as the intensity of a lamp. 0: the sky gives no light.
		float sky_ambient = 0.f;
		// What metal/rough surfaces mirror of the sky (rnd_sky_mirror.h), and how strongly; null: only the light above.
		driver::texture_handle sky_mirror;
		float sky_reflection = 0.f;

		// Convert to GPU-ready lights_params for render_context::write_lights().
		// Respects lights_params::MAX_LIGHT_COUNT limit.
		// Without the strength of the sky's reflection: the pass that binds the mirror sets it (rnd_draw_primitive.cpp).
		// `linear`: the colours decoded, for a view of a linear pipeline (render_packet_t::linear_color).
		rnd::lights_params to_gpu_params(bool linear = false) const {
			const auto shown = [linear](const auto& color) { return linear ? linear_of(color) : color; };
			rnd::lights_params result{};
			const int count = static_cast<int>(
				std::min(directional.size(),
				         static_cast<std::size_t>(rnd::lights_params::MAX_LIGHT_COUNT)));
			for (int i = 0; i < count; ++i) {
				result.directional_lights[i].direction = directional[i].direction;
				result.directional_lights[i].diffuse   = shown(directional[i].diffuse);
				result.directional_lights[i].ambient   = shown(directional[i].ambient);
				result.directional_lights[i].specular  = shown(directional[i].specular);
			}
			result.dir_light_count = count;
			const std::size_t point_count = std::min(points.size(), static_cast<std::size_t>(rnd::lights_params::MAX_LIGHT_COUNT));
			for (std::size_t i = 0; i < point_count; ++i) {
				const point_light_t& light = points[i];
				result.point_lights[i] = { light.position, light.range, shown(light.color) * light.intensity, light.cone_offset, light.direction, light.cone_scale };
			}
			result.point_light_count = static_cast<int>(point_count);
			for (std::size_t i = 0; i < sky.size(); ++i) {
				result.sky[i] = glm::vec4{ shown(sky[i]) * sky_ambient, 0.f };
			}
			return result;
		}
	};

} // namespace rnd
