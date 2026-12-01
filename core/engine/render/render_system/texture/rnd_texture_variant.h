#pragma once
#include <snk/model_codec/res_tag.h>
#include <cstdint>
#include <string>

namespace rnd
{
	// The tag of a downscaled variant of a texture (#1611): `<texture>?max=N`, N in 1..16384.
	inline constexpr std::uint32_t k_max_variant_side = 16384;

	struct variant_split
	{
		// The desc of the texture: the tag without its query (the tag itself when it has none).
		res::tag source;
		// 0 for a tag without a query.
		std::uint32_t max_side = 0;
		// Why the query is not the one form that is understood; empty when it is, or when there is none.
		std::string problem;
	};

	variant_split split_texture_variant(const res::tag& tag);
}
