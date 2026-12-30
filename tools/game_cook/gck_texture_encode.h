#pragma once
#include <snk/image/img_ktx2.h>
#include <cstddef>
#include <cstdint>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

// Pictures compressed for the GPU (#2103).
namespace gck
{
	// Raised when the same picture would give other bytes: the cache of the cook keeps files by it.
	inline constexpr std::string_view k_texture_encoder_version = "1";

	struct encoded_texture
	{
		// Without levels when the picture stays as it is; `kept` says why.
		img::block_image image;
		std::string kept;
	};

	// `picture`: the bytes of a PNG or JPEG file. All levels, each the mean of the one before, as the driver makes them for a
	// picture that is not compressed. `wanted` bc5 is for a normal map; one with a normal that points into the surface, or
	// with an alpha, has no form in two channels and becomes bc7. Uses every core; the result does not depend on their number.
	encoded_texture encode_texture(std::span<const std::byte> picture, img::block_format wanted, std::stop_token stop);

	// Level 0 and its smaller levels, RGBA8.
	std::vector<std::vector<std::uint8_t>> mip_chain(std::vector<std::uint8_t> rgba, std::uint32_t width, std::uint32_t height);
}
