#pragma once
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <vector>

// How the bytes of a pack entry are compressed: zstd, and nothing else calls it. The two functions have a file each: a game links
// the static engine and takes the second only, the compressor is not in it (#2103).
namespace res::pack_codec
{
	// Empty on success, else why not. `out` stays empty when compressing saves less than k_least_saving_percent, too little
	// for the decompression at every load (a PNG, a very small file). The same bytes give the same result.
	std::string compress(std::span<const std::byte> content, std::vector<std::byte>& out);
	inline constexpr std::uint64_t k_least_saving_percent = 5;

	// `packed` may be anything. Empty on success, else why not: it is damaged or its content has not `content_size` bytes.
	// `out` is allocated only when `packed` itself names that size; the caller limits it.
	std::string decompress(std::span<const std::byte> packed, std::uint64_t content_size, std::vector<std::byte>& out);
}
