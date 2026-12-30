#pragma once
#include <snk/common/snk_api.h>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

// A picture compressed for the GPU, in a KTX2 file (https://registry.khronos.org/KTX/specs/2.0/ktxspec.v2.html): what the cook
// makes of a texture (#2103). Only what the engine writes is read: one 2D picture in BC7 or BC5, its rows from the bottom up
// (KTXorientation "ru"), no supercompression.
namespace img
{
	// Both have 16 bytes a block of 4 x 4 texels. bc7: four channels; bc5: two, the others read as 0 and 1.
	enum class block_format : std::uint8_t { bc7, bc5 };

	inline constexpr std::uint32_t max_ktx2_side = 16384;

	// The bytes of one level of `width` x `height` texels; a block at the edge is stored whole.
	constexpr std::uint64_t block_level_bytes(std::uint32_t width, std::uint32_t height) noexcept
	{
		return (std::uint64_t{ width } + 3) / 4 * ((std::uint64_t{ height } + 3) / 4) * 16;
	}
	// The side of level `level` of a picture whose side is `side`.
	constexpr std::uint32_t mip_side(std::uint32_t side, std::uint32_t level) noexcept
	{
		const std::uint32_t shrunk = level < 32 ? side >> level : 0;
		return shrunk > 0 ? shrunk : 1;
	}
	SNK_API std::uint32_t full_mip_chain(std::uint32_t width, std::uint32_t height) noexcept;

	struct block_image
	{
		block_format format = block_format::bc7;
		std::uint32_t width = 0;
		std::uint32_t height = 0;
		// The largest first, each of half the sides of the one before.
		std::vector<std::vector<std::byte>> levels;
	};

	SNK_API bool is_ktx2(std::span<const std::byte> file) noexcept;
	// The same picture gives the same bytes.
	SNK_API std::vector<std::byte> write_ktx2(const block_image& image);
	// Empty on success, else why not. The file may be anything: nothing is allocated before its sizes are checked against it.
	SNK_API std::string read_ktx2(std::span<const std::byte> file, block_image& out);
}
