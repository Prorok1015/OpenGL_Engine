#include <snk/render/rnd_sky_light.h>
#include <snk/driver/rnd_driver_interface.h>
#include <snk/render/rnd_color_space.h>

#include <glm/glm.hpp>
#include <glm/gtc/color_space.hpp>

#include <algorithm>
#include <cstddef>

namespace
{
	// On the sky of the engine this many points a side are within 0.2 of 255 of all the pixels.
	constexpr int k_points = 64;

	std::array<float, 256> decoded_bytes()
	{
		std::array<float, 256> out{};
		for (std::size_t i = 0; i < out.size(); ++i) {
			out[i] = rnd::linear_of(glm::vec3{ static_cast<float>(i) / 255.f }).x;
		}
		return out;
	}

	// Where a cubemap is read for the point (s, t) of a face, both from -1 to 1 (the table of the GL specification).
	glm::vec3 direction_of(std::size_t face, float s, float t)
	{
		switch (face) {
		case 0: return { 1.f, -t, -s };
		case 1: return { -1.f, -t, s };
		case 2: return { s, 1.f, t };
		case 3: return { s, -1.f, -t };
		case 4: return { s, -t, 1.f };
		default: return { -s, -t, -1.f };
		}
	}
}

rnd::sky_light rnd::sky_light_of(std::span<const sky_face, 6> faces)
{
	static const std::array<float, 256> decoded = decoded_bytes();
	std::array<glm::vec3, 6> sums{};
	std::array<float, 6> weights{};
	for (std::size_t face = 0; face < faces.size(); ++face) {
		const auto [pixels, side, channels] = faces[face];
		if (!pixels || side < 1 || channels < 1) continue;
		const auto pixel_of = [side = side](int point) { return static_cast<std::size_t>((2 * point + 1) * static_cast<long long>(side) / (2 * k_points)); };
		for (int y = 0; y < k_points; ++y) {
			for (int x = 0; x < k_points; ++x) {
				const unsigned char* pixel = pixels + (pixel_of(y) * static_cast<std::size_t>(side) + pixel_of(x)) * static_cast<std::size_t>(channels);
				const glm::vec3 color = channels < 3 ? glm::vec3{ decoded[pixel[0]] }
					: glm::vec3{ decoded[pixel[0]], decoded[pixel[1]], decoded[pixel[2]] };
				const auto at = [](int point) { return (static_cast<float>(point) + 0.5f) / (k_points * 0.5f) - 1.f; };
				// sky.vert reads the cubemap at the opposite of the way one looks.
				const glm::vec3 seen_at = -direction_of(face, at(x), at(y));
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
