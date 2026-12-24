#include <snk/font_rasterizer/fnt_kerning.h>
#include <snk/render/text/rnd_codepoint_range.h>

#include <algorithm>
#include <bit>
#include <cstring>
#include <iterator>
#include <new>
#include <map>
#include <unordered_set>
#include <utility>

// Not in an anonymous namespace: the ASan unit_tests does not link with a catch of a TU-local type (cmake/Sanitizers.cmake).
namespace fnt_kerning_detail
{
	struct damaged {};
}

namespace
{
	using fnt_kerning_detail::damaged;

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

		std::int16_t s16(std::uint64_t at) const noexcept
		{
			return static_cast<std::int16_t>(u16(at));
		}

		std::uint32_t u32(std::uint64_t at) const noexcept
		{
			return (u16(at) << 16) | u16(at + 2);
		}

		bool has_tag(std::uint64_t at, const char (&tag)[5]) const noexcept
		{
			return std::memcmp(m_bytes.data() + at, tag, 4) == 0;
		}

		std::uint64_t size() const noexcept
		{
			return m_bytes.size();
		}

	private:
		std::span<const std::byte> m_bytes;
	};

	// The glyphs pairs are asked for, and the pairs found so far: a pair is settled by the first subtable that has it, as in FreeType.
	class pair_sink
	{
	public:
		pair_sink(std::span<const std::uint32_t> glyphs, std::uint32_t glyph_count)
			: m_glyphs(glyphs)
			, m_position(glyph_count, -1)
			, m_settled(glyphs.size() * glyphs.size())
		{
			for (std::size_t i = 0; i < glyphs.size(); ++i) {
				if (glyphs[i] < glyph_count) m_position[glyphs[i]] = static_cast<std::int32_t>(i);
			}
		}

		std::span<const std::uint32_t> glyphs() const noexcept { return m_glyphs; }

		std::int32_t position_of(std::uint32_t glyph) const noexcept
		{
			return glyph < m_position.size() ? m_position[glyph] : -1;
		}

		void step(std::uint64_t count)
		{
			m_steps += count;
			if (m_steps > fnt::k_max_kerning_steps) throw damaged{};
		}

		bool settled(std::size_t left, std::size_t right) const { return m_settled[left * m_glyphs.size() + right]; }

		void settle(std::size_t left, std::size_t right, std::int16_t value)
		{
			m_settled[left * m_glyphs.size() + right] = true;
			if (value == 0) return;
			if (m_pairs.size() >= fnt::k_max_kerning_pairs) throw damaged{};
			m_pairs.push_back({ m_glyphs[left], m_glyphs[right], value });
		}

		std::vector<rnd::kerning_pair> take_sorted()
		{
			std::ranges::sort(m_pairs, [](const rnd::kerning_pair& a, const rnd::kerning_pair& b) {
				return a.left != b.left ? a.left < b.left : a.right < b.right;
			});
			return std::move(m_pairs);
		}

	private:
		std::span<const std::uint32_t> m_glyphs;
		std::vector<std::int32_t> m_position;
		std::vector<bool> m_settled;
		std::vector<rnd::kerning_pair> m_pairs;
		std::uint64_t m_steps = 0;
	};

	// ---- kern, format 0 ----

	struct kern_subtable
	{
		std::uint64_t pairs = 0;
		std::uint32_t count = 0;
		bool override_values = false;
	};

	std::vector<kern_subtable> kern_subtables(const table_reader& t)
	{
		std::vector<kern_subtable> found;
		if (!t.fits(0, 4)) return found;
		const std::uint32_t tables = std::min<std::uint32_t>(t.u16(2), 32);
		std::uint64_t at = 4;
		for (std::uint32_t i = 0; i < tables && t.fits(at, 6); ++i) {
			const std::uint32_t length = t.u16(at + 2);
			const std::uint32_t coverage = t.u16(at + 4);
			if (length <= 6 + 8) break;
			const std::uint64_t next = std::min<std::uint64_t>(at + length, t.size());
			const bool horizontal_format_0 = (coverage >> 8) == 0 && (coverage & 3u) == 1 && at + 6 + 8 <= next;
			if (horizontal_format_0) {
				const std::uint64_t pairs = at + 14;
				const std::uint64_t room = (next - pairs) / 6;
				found.push_back({ pairs, static_cast<std::uint32_t>(std::min<std::uint64_t>(t.u16(at + 6), room)), (coverage & 8u) != 0 });
			}
			at = next;
		}
		return found;
	}

	void read_kern(const table_reader& t, const std::vector<kern_subtable>& subtables, pair_sink& sink)
	{
		std::map<std::pair<std::size_t, std::size_t>, std::int32_t> sums;
		for (const kern_subtable& subtable : subtables) {
			sink.step(subtable.count + 1ull);
			std::map<std::pair<std::size_t, std::size_t>, std::int16_t> first;
			for (std::uint32_t i = 0; i < subtable.count; ++i) {
				const std::uint64_t record = subtable.pairs + 6ull * i;
				const std::int32_t left = sink.position_of(t.u16(record));
				const std::int32_t right = sink.position_of(t.u16(record + 2));
				if (left < 0 || right < 0) continue;
				first.try_emplace({ static_cast<std::size_t>(left), static_cast<std::size_t>(right) }, t.s16(record + 4));
			}
			for (const auto& [key, value] : first) {
				std::int32_t& sum = sums[key];
				sum = subtable.override_values ? value : sum + value;
				if (sums.size() > fnt::k_max_kerning_pairs) throw damaged{};
			}
		}
		for (const auto& [key, sum] : sums) {
			sink.settle(key.first, key.second, static_cast<std::int16_t>(std::clamp<std::int32_t>(sum, INT16_MIN, INT16_MAX)));
		}
	}

	// ---- GPOS ----

	constexpr std::uint32_t k_pair_adjustment = 2;
	constexpr std::uint32_t k_extension = 9;
	constexpr std::uint32_t k_x_advance_only = 0x0004;

	// A Coverage table whose arrays are in the table; the index of a glyph in it (-1: not covered), as FreeType searches it.
	struct coverage_table
	{
		std::uint64_t at = 0;
		std::uint32_t format = 0;
		std::uint32_t count = 0;
	};

	coverage_table checked_coverage(const table_reader& t, std::uint64_t at)
	{
		if (!t.fits(at, 4)) throw damaged{};
		const coverage_table coverage{ at, t.u16(at), t.u16(at + 2) };
		if (coverage.format == 1 && t.fits(at + 4, 2ull * coverage.count)) return coverage;
		if (coverage.format == 2 && t.fits(at + 4, 6ull * coverage.count)) return coverage;
		throw damaged{};
	}

	std::int64_t coverage_index(const table_reader& t, const coverage_table& coverage, std::uint32_t glyph)
	{
		std::int64_t low = 0;
		std::int64_t high = static_cast<std::int64_t>(coverage.count) - 1;
		while (low <= high) {
			const std::uint64_t mid = static_cast<std::uint64_t>((low + high) >> 1);
			if (coverage.format == 1) {
				const std::uint32_t found = t.u16(coverage.at + 4 + 2 * mid);
				if (glyph < found) high = static_cast<std::int64_t>(mid) - 1;
				else if (glyph > found) low = static_cast<std::int64_t>(mid) + 1;
				else return static_cast<std::int64_t>(mid);
			} else {
				const std::uint64_t record = coverage.at + 4 + 6 * mid;
				const std::uint32_t first = t.u16(record);
				const std::uint32_t last = t.u16(record + 2);
				if (glyph < first) high = static_cast<std::int64_t>(mid) - 1;
				else if (glyph > last) low = static_cast<std::int64_t>(mid) + 1;
				else return static_cast<std::int64_t>(t.u16(record + 4)) + glyph - first;
			}
		}
		return -1;
	}

	struct class_def_table
	{
		std::uint64_t at = 0;
		std::uint32_t format = 0;
	};

	class_def_table checked_class_def(const table_reader& t, std::uint64_t at)
	{
		if (!t.fits(at, 4)) throw damaged{};
		const std::uint32_t format = t.u16(at);
		if (format == 1 && t.fits(at, 6) && t.fits(at + 6, 2ull * t.u16(at + 4))) return { at, format };
		if (format == 2 && t.fits(at + 4, 6ull * t.u16(at + 2))) return { at, format };
		throw damaged{};
	}

	std::uint32_t class_of(const table_reader& t, const class_def_table& def, std::uint32_t glyph)
	{
		if (def.format == 1) {
			const std::uint32_t start = t.u16(def.at + 2);
			const std::uint32_t count = t.u16(def.at + 4);
			return glyph >= start && glyph < start + count ? t.u16(def.at + 6 + 2ull * (glyph - start)) : 0;
		}
		std::int64_t low = 0;
		std::int64_t high = static_cast<std::int64_t>(t.u16(def.at + 2)) - 1;
		while (low <= high) {
			const std::uint64_t mid = static_cast<std::uint64_t>((low + high) >> 1);
			const std::uint64_t record = def.at + 4 + 6 * mid;
			if (glyph < t.u16(record)) high = static_cast<std::int64_t>(mid) - 1;
			else if (glyph > t.u16(record + 2)) low = static_cast<std::int64_t>(mid) + 1;
			else return t.u16(record + 4);
		}
		return 0;
	}

	// What one search of a table costs in steps: its binary search reads about log2(entries) records.
	std::uint64_t search_cost(std::uint32_t entries)
	{
		return 1ull + std::bit_width(entries);
	}

	std::uint64_t class_def_cost(const table_reader& t, const class_def_table& def)
	{
		return def.format == 2 ? search_cost(t.u16(def.at + 2)) : 1;
	}

	void read_pair_pos_format_1(const table_reader& t, std::uint64_t at, const coverage_table& coverage, pair_sink& sink)
	{
		if (!t.fits(at, 10)) throw damaged{};
		const std::uint32_t pair_sets = t.u16(at + 8);
		if (!t.fits(at + 10, 2ull * pair_sets)) throw damaged{};
		const auto glyphs = sink.glyphs();
		sink.step(glyphs.size() * search_cost(coverage.count));
		for (std::size_t left = 0; left < glyphs.size(); ++left) {
			const std::int64_t index = coverage_index(t, coverage, glyphs[left]);
			if (index < 0) continue;
			if (index >= pair_sets) throw damaged{};
			const std::uint64_t pair_set = at + t.u16(at + 10 + 2 * static_cast<std::uint64_t>(index));
			if (!t.fits(pair_set, 2)) throw damaged{};
			const std::uint32_t count = t.u16(pair_set);
			if (!t.fits(pair_set + 2, 4ull * count)) throw damaged{};
			sink.step(count + 1ull);
			for (std::uint32_t i = 0; i < count; ++i) {
				const std::uint64_t record = pair_set + 2 + 4ull * i;
				const std::int32_t right = sink.position_of(t.u16(record));
				if (right >= 0 && !sink.settled(left, static_cast<std::size_t>(right))) {
					sink.settle(left, static_cast<std::size_t>(right), t.s16(record + 2));
				}
			}
		}
	}

	void read_pair_pos_format_2(const table_reader& t, std::uint64_t at, const coverage_table& coverage, pair_sink& sink)
	{
		if (!t.fits(at, 16)) throw damaged{};
		const class_def_table left_classes = checked_class_def(t, at + t.u16(at + 8));
		const class_def_table right_classes = checked_class_def(t, at + t.u16(at + 10));
		const std::uint32_t left_count = t.u16(at + 12);
		const std::uint32_t right_count = t.u16(at + 14);
		if (!t.fits(at + 16, 2ull * left_count * right_count)) throw damaged{};

		const auto glyphs = sink.glyphs();
		std::vector<std::uint32_t> right_class(glyphs.size());
		sink.step(glyphs.size() * (search_cost(coverage.count) + class_def_cost(t, right_classes)));
		for (std::size_t right = 0; right < glyphs.size(); ++right) {
			right_class[right] = class_of(t, right_classes, glyphs[right]);
			if (right_class[right] >= right_count) throw damaged{};
		}
		for (std::size_t left = 0; left < glyphs.size(); ++left) {
			if (coverage_index(t, coverage, glyphs[left]) < 0) continue;
			const std::uint32_t left_class = class_of(t, left_classes, glyphs[left]);
			if (left_class >= left_count) throw damaged{};
			sink.step(glyphs.size() + class_def_cost(t, left_classes));
			for (std::size_t right = 0; right < glyphs.size(); ++right) {
				if (right_class[right] == 0 || sink.settled(left, right)) continue;
				sink.settle(left, right, t.s16(at + 16 + 2ull * (static_cast<std::uint64_t>(left_class) * right_count + right_class[right])));
			}
		}
	}

	void read_pair_pos(const table_reader& t, std::uint64_t at, pair_sink& sink)
	{
		if (!t.fits(at, 8)) throw damaged{};
		if (t.u16(at + 4) != k_x_advance_only || t.u16(at + 6) != 0) return;
		const coverage_table coverage = checked_coverage(t, at + t.u16(at + 2));
		switch (t.u16(at)) {
		case 1: read_pair_pos_format_1(t, at, coverage, sink); return;
		case 2: read_pair_pos_format_2(t, at, coverage, sink); return;
		default: throw damaged{};
		}
	}

	void read_lookup(const table_reader& t, std::uint64_t lookup_list, std::uint32_t lookup_count, std::uint32_t index, std::vector<bool>& seen_lookups,
		std::unordered_set<std::uint64_t>& seen_subtables, pair_sink& sink)
	{
		if (index >= lookup_count) throw damaged{};
		if (seen_lookups[index]) return;
		seen_lookups[index] = true;
		const std::uint64_t entry = lookup_list + 2 + 2ull * index;
		if (!t.fits(entry, 2)) throw damaged{};
		const std::uint64_t lookup = lookup_list + t.u16(entry);
		if (!t.fits(lookup, 6)) throw damaged{};
		const std::uint32_t type = t.u16(lookup);
		const std::uint32_t count = t.u16(lookup + 4);
		if (!t.fits(lookup + 6, 2ull * count)) throw damaged{};
		sink.step(count + 1ull);
		for (std::uint32_t i = 0; i < count; ++i) {
			std::uint64_t subtable = lookup + t.u16(lookup + 6 + 2ull * i);
			std::uint32_t subtable_type = type;
			if (type == k_extension) {
				if (!t.fits(subtable, 8)) throw damaged{};
				subtable_type = t.u16(subtable + 2);
				subtable += t.u32(subtable + 4);
			}
			if (subtable_type != k_pair_adjustment) continue;
			if (seen_subtables.insert(subtable).second) read_pair_pos(t, subtable, sink);
		}
	}

	void read_gpos(const table_reader& t, pair_sink& sink)
	{
		if (!t.fits(0, 10) || t.u16(0) != 1) throw damaged{};
		const std::uint64_t feature_list = t.u16(6);
		const std::uint64_t lookup_list = t.u16(8);
		if (!t.fits(feature_list, 2) || !t.fits(lookup_list, 2)) throw damaged{};
		const std::uint32_t feature_count = t.u16(feature_list);
		if (!t.fits(feature_list + 2, 6ull * feature_count)) throw damaged{};
		const std::uint32_t lookup_count = t.u16(lookup_list);

		std::vector<bool> seen_lookups(lookup_count);
		std::unordered_set<std::uint64_t> seen_subtables;
		for (std::uint32_t f = 0; f < feature_count; ++f) {
			const std::uint64_t record = feature_list + 2 + 6ull * f;
			if (!t.has_tag(record, "kern")) continue;
			const std::uint64_t feature = feature_list + t.u16(record + 4);
			if (!t.fits(feature, 4)) throw damaged{};
			const std::uint32_t indices = t.u16(feature + 2);
			if (!t.fits(feature + 4, 2ull * indices)) throw damaged{};
			for (std::uint32_t i = 0; i < indices; ++i) {
				sink.step(1);
				read_lookup(t, lookup_list, lookup_count, t.u16(feature + 4 + 2ull * i), seen_lookups, seen_subtables, sink);
			}
		}
	}
}

fnt::kerning_read fnt::read_kerning(std::span<const std::byte> kern_table, std::span<const std::byte> gpos_table,
	std::span<const std::uint32_t> glyphs, std::uint32_t glyph_count)
{
	kerning_read result;
	if (glyphs.empty()) return result;
	if (glyphs.size() > rnd::k_max_charset_codepoints) {
		result.left_out = true;
		return result;
	}
	try {
		glyph_count = std::min<std::uint32_t>(glyph_count, 65536);
		std::vector<std::uint32_t> usable;
		usable.reserve(glyphs.size());
		std::ranges::copy_if(glyphs, std::back_inserter(usable), [glyph_count](std::uint32_t glyph) { return glyph < glyph_count; });
		pair_sink sink(usable, glyph_count);
		const table_reader kern(kern_table);
		if (const auto subtables = kern_subtables(kern); !subtables.empty()) {
			read_kern(kern, subtables, sink);
		} else if (!gpos_table.empty()) {
			read_gpos(table_reader(gpos_table), sink);
		}
		result.pairs = sink.take_sorted();
	} catch (const damaged&) {
		result.left_out = true;
	} catch (const std::bad_alloc&) {
		result.left_out = true;
	}
	return result;
}
