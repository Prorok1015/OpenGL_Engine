#pragma once
#include <snk/common/snk_api.h>
#include <snk/driver/rnd_handle.h>

#include <glm/vec3.hpp>

#include <array>
#include <span>
#include <vector>

// The light of a sky (#2043): six colours made of its cubemap, for surfaces turned to +X, -X, +Y, -Y, +Z and -Z of the world.
namespace rnd::driver
{
	class driver_interface;
}

namespace rnd
{
	struct sky_light
	{
		// Colours of the screen (sRGB), as every colour of a light. A sky of one colour gives that colour.
		std::array<glm::vec3, 6> colors{};
	};

	// A face as it is uploaded: 8 bits a channel, `side` by `side`, rows one after another.
	struct sky_face
	{
		const unsigned char* pixels = nullptr;
		int side = 0;
		// 1 is grey, 3 and 4 start with red, green and blue.
		int channels = 0;
	};

	// The faces in the order of the cubemap: +X, -X, +Y, -Y, +Z, -Z. The cost does not depend on their size.
	SNK_API sky_light sky_light_of(std::span<const sky_face, 6> faces);

	// The light of every cubemap there is, by its texture: one that is loaded again or unloaded takes its light along. Main thread.
	class sky_lights
	{
	public:
		const sky_light* find(driver::texture_handle cubemap) const;
		// Forgets the lights of the textures `drv` has no more.
		void add(const driver::driver_interface& drv, driver::texture_handle cubemap, const sky_light& light);

	private:
		struct entry
		{
			driver::texture_handle cubemap;
			sky_light light;
		};
		std::vector<entry> m_lights;
	};
}
