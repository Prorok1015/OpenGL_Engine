#include "rnd_texture_variant.h"
#include <snk/common/engine_assert.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <charconv>
#include <cstddef>
#include <format>
#include <string_view>

rnd::variant_split rnd::split_texture_variant(const res::tag& tag)
{
	variant_split result;
	result.source = tag;
	const std::string_view full = tag.view();
	const std::size_t query = full.find('?');
	if (query == std::string_view::npos) return result;

	result.source = res::tag{ full.substr(0, query) };
	const std::string_view text = full.substr(query + 1);
	constexpr std::string_view key = "max=";
	std::uint32_t value = 0;
	const bool well_formed = text.starts_with(key) && text.size() > key.size() && text.size() <= key.size() + 5;
	if (well_formed) {
		const std::string_view digits = text.substr(key.size());
		const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), value);
		if (parsed.ec != std::errc{} || parsed.ptr != digits.data() + digits.size() || digits.front() == '0') value = 0;
	}
	if (value < 1 || value > k_max_variant_side) {
		result.problem = std::format("texture '{}': only the query ?max=N (a whole number from 1 to {}) is understood", full, k_max_variant_side);
		return result;
	}
	result.max_side = value;
	return result;
}

std::uint64_t rnd::variant_image::byte_size() const
{
	std::uint64_t size = bytes.size();
	for (std::size_t level = first_level; blocks && level < blocks->levels.size(); ++level) size += blocks->levels[level].size();
	return size;
}

res::tag rnd::texture_variant_tag(const res::tag& base, std::uint32_t max_side)
{
	ASSERT_MSG(base.view().find('?') == std::string_view::npos, "texture_variant_tag: the base tag has a query already");
	ASSERT_MSG(max_side >= 1 && max_side <= k_max_variant_side, "texture_variant_tag: max_side must be from 1 to 16384");
	return res::tag{ std::format("{}?max={}", base.view(), max_side) };
}
