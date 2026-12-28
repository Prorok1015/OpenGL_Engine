#pragma once
#include <snk/render/rnd_color_space.h>

#include <glm/glm.hpp>

#include <array>
#include <cstddef>

// Where a cubemap keeps what lies in a direction: the table of the GL specification.
namespace rnd::cube_faces
{
	// The direction of the point (s, t) of a face, both from -1 to 1; not of unit length.
	inline glm::vec3 direction_of(std::size_t face, float s, float t)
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

	struct point
	{
		std::size_t face;
		float s;
		float t;
	};

	inline point point_of(const glm::vec3& way)
	{
		const glm::vec3 size = glm::abs(way);
		if (size.x >= size.y && size.x >= size.z) return { way.x > 0.f ? std::size_t{ 0 } : 1, (way.x > 0.f ? -way.z : way.z) / size.x, -way.y / size.x };
		if (size.y >= size.z) return { way.y > 0.f ? std::size_t{ 2 } : 3, way.x / size.y, (way.y > 0.f ? way.z : -way.z) / size.y };
		return { way.z > 0.f ? std::size_t{ 4 } : 5, (way.z > 0.f ? way.x : -way.x) / size.z, -way.y / size.z };
	}

	// The light of every byte of an sRGB picture.
	inline const std::array<float, 256>& decoded_bytes()
	{
		static const std::array<float, 256> decoded = [] {
			std::array<float, 256> out{};
			for (std::size_t i = 0; i < out.size(); ++i) out[i] = linear_of(glm::vec3{ static_cast<float>(i) / 255.f }).x;
			return out;
		}();
		return decoded;
	}

	inline glm::vec3 light_of(const unsigned char* pixel, int channels)
	{
		const std::array<float, 256>& decoded = decoded_bytes();
		return channels < 3 ? glm::vec3{ decoded[pixel[0]] } : glm::vec3{ decoded[pixel[0]], decoded[pixel[1]], decoded[pixel[2]] };
	}
}
