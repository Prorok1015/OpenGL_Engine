#pragma once
#include <snk/asset_references/arf_references.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

// The direct references of a desc file (EPIC-57 section 6.3, #774), as the asset database keeps them for "Used by" and
// asset.usages. Reading them is snk::asset_references, shared with the game cook.
namespace edt
{
	using arf::classify_reference;
	using arf::collect_raw_references;
	using arf::raw_reference;
	using arf::reference_place;
	using arf::usage_kind;
	using arf::usage_kind_name;

	// The biggest file the references are read from: a level may be this big (Save As over a level reads it up to here).
	inline constexpr std::uint64_t k_level_file_limit = std::uint64_t{ 64 } << 20;

	// The references of one file as the database keeps them: shared, never changed, so a record is copied cheaply (a walk
	// copies every record). Null: none.
	using raw_reference_list = std::shared_ptr<const std::vector<raw_reference>>;

	inline std::span<const raw_reference> references_in(const raw_reference_list& list)
	{
		return list ? std::span<const raw_reference>(*list) : std::span<const raw_reference>{};
	}

	inline bool same_references(const raw_reference_list& a, const raw_reference_list& b)
	{
		return a == b || std::ranges::equal(references_in(a), references_in(b));
	}
}
