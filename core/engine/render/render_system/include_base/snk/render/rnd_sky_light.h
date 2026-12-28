#pragma once
#include <snk/common/snk_api.h>
#include <snk/model_codec/res_tag.h>

#include <glm/vec3.hpp>

#include <array>
#include <span>
#include <unordered_map>

// The light of a sky (#2043): six colours made of its cubemap, for surfaces turned to +X, -X, +Y, -Y, +Z and -Z of the world.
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

	// The light of every sky whose cubemap was uploaded, by the tag of the cubemap. Main thread.
	class sky_lights
	{
	public:
		const sky_light* find(const res::tag& cubemap) const;
		void set(const res::tag& cubemap, const sky_light& light);
		void forget(const res::tag& cubemap);

	private:
		std::unordered_map<res::tag, sky_light> m_lights;
	};
}
