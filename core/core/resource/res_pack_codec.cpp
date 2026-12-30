#include "res_pack_codec.h"
#include <zstd.h>
#include <format>
#include <memory>
#include <utility>

namespace
{
	// Measured on textures and geometry (#2103): level 12 saves nothing more, level 15 only on geometry, four times slower.
	constexpr int k_level = 9;

	struct context_deleter
	{
		void operator()(ZSTD_CCtx* context) const { ZSTD_freeCCtx(context); }
	};

	bool worth_it(std::size_t packed, std::size_t content)
	{
		return packed < content - content / 20;
	}
}

std::string res::pack_codec::compress(std::span<const std::byte> content, std::vector<std::byte>& out)
{
	out.clear();
	const std::unique_ptr<ZSTD_CCtx, context_deleter> context(ZSTD_createCCtx());
	if (!context) return "no memory to compress it";
	ZSTD_CCtx_setParameter(context.get(), ZSTD_c_compressionLevel, k_level);
	// Damage is found when the entry is read, not as a broken resource.
	ZSTD_CCtx_setParameter(context.get(), ZSTD_c_checksumFlag, 1);

	std::vector<std::byte> packed(ZSTD_compressBound(content.size()));
	const std::size_t size = ZSTD_compress2(context.get(), packed.data(), packed.size(), content.data(), content.size());
	if (ZSTD_isError(size)) return std::format("cannot compress it: {}", ZSTD_getErrorName(size));
	if (!worth_it(size, content.size())) return {};
	packed.resize(size);
	out = std::move(packed);
	return {};
}

std::string res::pack_codec::decompress(std::span<const std::byte> packed, std::span<std::byte> out)
{
	const std::size_t size = ZSTD_decompress(out.data(), out.size(), packed.data(), packed.size());
	if (ZSTD_isError(size)) return std::format("the data is damaged: {}", ZSTD_getErrorName(size));
	if (size != out.size()) return std::format("the data is damaged: {} bytes instead of {}", size, out.size());
	return {};
}
