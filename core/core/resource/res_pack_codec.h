#pragma once
#include <cstddef>
#include <span>
#include <string>
#include <vector>

// How the bytes of a pack entry are compressed: zstd, and nothing else calls it.
namespace res::pack_codec
{
	// Empty on success, else why not. `out` stays empty when compressing saves too little to be worth the decompression at
	// every load (a PNG, a very small file). The same bytes give the same result.
	std::string compress(std::span<const std::byte> content, std::vector<std::byte>& out);

	// `out` has the size of the content. Empty on success, else why not: `packed` is damaged or holds another size.
	std::string decompress(std::span<const std::byte> packed, std::span<std::byte> out);
}
