#include "fnt_gpos_screen.h"

#include <cstring>

namespace
{
	class table_reader
	{
	public:
		explicit table_reader(std::span<const std::byte> bytes) : m_bytes(bytes) {}

		bool fits(std::uint64_t at, std::uint64_t length) const noexcept
		{
			return at + length <= m_bytes.size();
		}

		std::uint32_t u16(std::uint64_t at) const noexcept
		{
			return (std::to_integer<std::uint32_t>(m_bytes[at]) << 8) | std::to_integer<std::uint32_t>(m_bytes[at + 1]);
		}

		std::uint32_t u32(std::uint64_t at) const noexcept
		{
			return (u16(at) << 16) | u16(at + 2);
		}

		bool has_tag(std::uint64_t at, const char (&tag)[5]) const noexcept
		{
			return std::memcmp(m_bytes.data() + at, tag, 4) == 0;
		}

	private:
		std::span<const std::byte> m_bytes;
	};

	constexpr std::uint32_t k_pair_adjustment = 2;
	constexpr std::uint32_t k_extension = 9;
	constexpr std::uint32_t k_x_advance_only = 0x0004;

	bool coverage_is_safe(const table_reader& t, std::uint64_t at)
	{
		if (!t.fits(at, 4)) return false;
		const std::uint32_t count = t.u16(at + 2);
		switch (t.u16(at)) {
		case 1: return t.fits(at + 4, 2ull * count);
		case 2: return t.fits(at + 4, 6ull * count);
		default: return true;
		}
	}

	bool class_def_is_safe(const table_reader& t, std::uint64_t at)
	{
		if (!t.fits(at, 2)) return false;
		switch (t.u16(at)) {
		case 1: return t.fits(at, 6) && t.fits(at + 6, 2ull * t.u16(at + 4));
		case 2: return t.fits(at, 4) && t.fits(at + 4, 6ull * t.u16(at + 2));
		default: return true;
		}
	}

	bool pair_pos_is_safe(const table_reader& t, std::uint64_t at)
	{
		if (!t.fits(at, 8)) return false;
		if (t.u16(at + 4) != k_x_advance_only || t.u16(at + 6) != 0) return true;
		if (!coverage_is_safe(t, at + t.u16(at + 2))) return false;
		switch (t.u16(at)) {
		case 1: {
			if (!t.fits(at, 10)) return false;
			const std::uint32_t pair_sets = t.u16(at + 8);
			if (!t.fits(at + 10, 2ull * pair_sets)) return false;
			for (std::uint32_t i = 0; i < pair_sets; ++i) {
				const std::uint64_t pair_set = at + t.u16(at + 10 + 2ull * i);
				if (!t.fits(pair_set, 2) || !t.fits(pair_set + 2, 4ull * t.u16(pair_set))) return false;
			}
			return true;
		}
		case 2: {
			if (!t.fits(at, 16)) return false;
			return class_def_is_safe(t, at + t.u16(at + 8)) && class_def_is_safe(t, at + t.u16(at + 10))
				&& t.fits(at + 16, 2ull * t.u16(at + 12) * t.u16(at + 14));
		}
		default: return true;
		}
	}

	bool lookup_is_safe(const table_reader& t, std::uint64_t lookup_list, std::uint32_t lookup_count, std::uint32_t index, std::size_t& subtables_seen)
	{
		if (index >= lookup_count) return true;
		const std::uint64_t entry = lookup_list + 2 + 2ull * index;
		if (!t.fits(entry, 2)) return false;
		const std::uint64_t lookup = lookup_list + t.u16(entry);
		if (!t.fits(lookup, 6)) return false;
		const std::uint32_t type = t.u16(lookup);
		const std::uint32_t count = t.u16(lookup + 4);
		if (!t.fits(lookup + 6, 2ull * count)) return false;
		subtables_seen += count;
		if (subtables_seen > fnt::k_max_kern_subtables) return false;
		for (std::uint32_t i = 0; i < count; ++i) {
			std::uint64_t subtable = lookup + t.u16(lookup + 6 + 2ull * i);
			std::uint32_t subtable_type = type;
			if (type == k_extension) {
				if (!t.fits(subtable, 8)) return false;
				subtable_type = t.u16(subtable + 2);
				subtable += t.u32(subtable + 4);
			}
			if (subtable_type == k_pair_adjustment && !pair_pos_is_safe(t, subtable)) return false;
		}
		return true;
	}

	struct sfnt_directory
	{
		std::uint64_t at = 0;
		std::uint32_t table_count = 0;
	};

	std::optional<sfnt_directory> directory_of(const table_reader& t, std::uint32_t face_index)
	{
		std::uint64_t at = 0;
		if (t.fits(0, 12) && t.has_tag(0, "ttcf")) {
			if (!t.fits(8, 4) || face_index >= t.u32(8) || !t.fits(12 + 4ull * face_index, 4)) return std::nullopt;
			at = t.u32(12 + 4ull * face_index);
		}
		if (!t.fits(at, 12)) return std::nullopt;
		const std::uint32_t count = t.u16(at + 4);
		if (!t.fits(at + 12, 16ull * count)) return std::nullopt;
		return sfnt_directory{ at, count };
	}
}

bool fnt::gpos_kerning_is_safe(std::span<const std::byte> gpos_table)
{
	const table_reader t(gpos_table);
	if (!t.fits(0, 10)) return false;
	const std::uint64_t feature_list = t.u16(6);
	const std::uint64_t lookup_list = t.u16(8);
	if (!t.fits(feature_list, 2)) return false;
	const std::uint32_t feature_count = t.u16(feature_list);
	if (!t.fits(feature_list + 2, 6ull * feature_count) || !t.fits(lookup_list, 2)) return false;
	const std::uint32_t lookup_count = t.u16(lookup_list);

	std::size_t lookups_seen = 0;
	std::size_t subtables_seen = 0;
	for (std::uint32_t f = 0; f < feature_count; ++f) {
		const std::uint64_t record = feature_list + 2 + 6ull * f;
		if (!t.has_tag(record, "kern")) continue;
		const std::uint64_t feature = feature_list + t.u16(record + 4);
		if (!t.fits(feature, 4)) return false;
		const std::uint32_t indices = t.u16(feature + 2);
		if (!t.fits(feature + 4, 2ull * indices)) return false;
		lookups_seen += indices;
		if (lookups_seen > k_max_kern_lookups) return false;
		for (std::uint32_t i = 0; i < indices; ++i) {
			if (!lookup_is_safe(t, lookup_list, lookup_count, t.u16(feature + 4 + 2ull * i), subtables_seen)) return false;
		}
	}
	return true;
}

std::optional<fnt::gpos_screening> fnt::screen_gpos(std::span<const std::byte> font, std::uint32_t face_index)
{
	const table_reader t(font);
	const auto directory = directory_of(t, face_index);
	if (!directory) return std::nullopt;

	gpos_screening result;
	for (std::uint32_t i = 0; i < directory->table_count; ++i) {
		const std::uint64_t record = directory->at + 12 + 16ull * i;
		if (!t.has_tag(record, "GPOS")) continue;
		const std::uint64_t offset = t.u32(record + 8);
		const std::uint64_t length = t.u32(record + 12);
		if (t.fits(offset, length) && gpos_kerning_is_safe(font.subspan(offset, length))) continue;
		if (!result.patched) result.patched.emplace(font.begin(), font.end());
		(*result.patched)[record] = std::byte{ 'X' };
		result.hidden = true;
	}
	return result;
}
