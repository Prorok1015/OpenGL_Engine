#include "res_pack_codec.h"
#include <zstd.h>
#include <exception>
#include <format>

std::string res::pack_codec::decompress(std::span<const std::byte> packed, std::uint64_t content_size, std::vector<std::byte>& out)
{
	const unsigned long long named = ZSTD_getFrameContentSize(packed.data(), packed.size());
	if (named == ZSTD_CONTENTSIZE_ERROR || named == ZSTD_CONTENTSIZE_UNKNOWN) return "the data is damaged: not a zstd frame of a known size";
	if (named != content_size) return std::format("the data is damaged: it holds {} bytes, the pack says {}", named, content_size);
	try {
		out.resize(static_cast<std::size_t>(content_size));
	} catch (const std::exception& e) {
		return std::format("no memory for {} bytes ({})", content_size, e.what());
	}
	const std::size_t size = ZSTD_decompress(out.data(), out.size(), packed.data(), packed.size());
	if (ZSTD_isError(size)) return std::format("the data is damaged: {}", ZSTD_getErrorName(size));
	if (size != out.size()) return std::format("the data is damaged: {} bytes instead of {}", size, out.size());
	return {};
}
