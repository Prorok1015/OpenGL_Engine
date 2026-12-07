#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace fnt
{
	// FreeType 2.13.3 reads the GPOS table for kerning without any bounds check and loops over counts taken from the file, so a damaged
	// or hostile table reads outside the font or keeps FreeType busy for minutes. This walks exactly what that code follows (the
	// `kern` feature, its lookups, their pair-adjustment subtables) with every offset and count checked against the table, and
	// refuses a table with more `kern` lookups or subtables than any real font has: the work of one kerning answer stays small.
	inline constexpr std::size_t k_max_kern_lookups = 32;
	inline constexpr std::size_t k_max_kern_subtables = 128;

	bool gpos_kerning_is_safe(std::span<const std::byte> gpos_table);

	struct gpos_screening
	{
		// The font with every unsafe GPOS table hidden from FreeType (its tag renamed); empty when the font needed no change.
		std::optional<std::vector<std::byte>> patched;
		bool hidden = false;
	};

	// nullopt when the table directory of the face does not read: such a font is refused. face_index as for FT_New_Memory_Face.
	std::optional<gpos_screening> screen_gpos(std::span<const std::byte> font, std::uint32_t face_index);
}
