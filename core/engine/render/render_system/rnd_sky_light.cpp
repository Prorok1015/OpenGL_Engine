#include <snk/render/rnd_sky_light.h>
#include "rnd_cube_faces.h"
#include <snk/driver/rnd_driver_interface.h>

#include <glm/glm.hpp>
#include <glm/gtc/color_space.hpp>

#include <algorithm>
#include <cstddef>

namespace
{
	// On the sky of the engine this many points a side are within 0.2 of 255 of all the pixels.
	constexpr int k_points = 64;
}

rnd::sky_light rnd::sky_light_of(std::span<const sky_face, 6> faces)
{
	std::array<glm::vec3, 6> sums{};
	std::array<float, 6> weights{};
	for (std::size_t face = 0; face < faces.size(); ++face) {
		const auto [pixels, side, channels] = faces[face];
		if (!pixels || side < 1 || channels < 1) continue;
		const auto pixel_of = [side = side](int point) { return static_cast<std::size_t>((2 * point + 1) * static_cast<long long>(side) / (2 * k_points)); };
		for (int y = 0; y < k_points; ++y) {
			for (int x = 0; x < k_points; ++x) {
				const unsigned char* pixel = pixels + (pixel_of(y) * static_cast<std::size_t>(side) + pixel_of(x)) * static_cast<std::size_t>(channels);
				const glm::vec3 color = cube_faces::light_of(pixel, channels);
				const auto at = [](int point) { return (static_cast<float>(point) + 0.5f) / (k_points * 0.5f) - 1.f; };
				// sky.vert reads the cubemap at the opposite of the way one looks.
				const glm::vec3 seen_at = -cube_faces::direction_of(face, at(x), at(y));
				// The solid angle of the point, and one length more for the cosine below.
				const float squared = glm::dot(seen_at, seen_at);
				const float weight = 1.f / (squared * squared);
				for (std::size_t side_of_world = 0; side_of_world < sums.size(); ++side_of_world) {
					const float along = seen_at[static_cast<glm::length_t>(side_of_world / 2)];
					const float share = std::max(side_of_world % 2 == 0 ? along : -along, 0.f) * weight;
					sums[side_of_world] += color * share;
					weights[side_of_world] += share;
				}
			}
		}
	}
	sky_light out;
	for (std::size_t i = 0; i < sums.size(); ++i) {
		if (weights[i] > 0.f) out.colors[i] = glm::convertLinearToSRGB(sums[i] / weights[i]);
	}
	return out;
}

const rnd::sky_light* rnd::sky_lights::find(driver::texture_handle cubemap) const
{
	const auto found = std::ranges::find(m_lights, cubemap, &entry::cubemap);
	return found == m_lights.end() ? nullptr : &found->light;
}

void rnd::sky_lights::add(const driver::driver_interface& drv, driver::texture_handle cubemap, const sky_light& light)
{
	std::erase_if(m_lights, [&drv](const entry& each) { return !drv.is_alive(each.cubemap); });
	if (cubemap) m_lights.push_back({ cubemap, light });
}
