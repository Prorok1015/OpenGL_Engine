#include <snk/font_rasterizer/fnt_kerning.h>
#include <snk/render/text/rnd_codepoint_range.h>

#include <boost/test/unit_test.hpp>

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

// #1652: the kerning read from `kern` and GPOS tables built here byte by byte, with the values worked out by hand; and the tables
// that are damaged or built to take long (no FreeType here: its GPOS kerning is off, fnt::read_kerning reads the tables itself).

namespace
{
	using bytes = std::vector<std::byte>;

	class builder
	{
	public:
		builder& u16(std::uint32_t value)
		{
			m_bytes.push_back(static_cast<std::byte>((value >> 8) & 0xFF));
			m_bytes.push_back(static_cast<std::byte>(value & 0xFF));
			return *this;
		}

		builder& s16(int value)
		{
			return u16(static_cast<std::uint16_t>(value));
		}

		builder& u32(std::uint32_t value)
		{
			return u16(value >> 16).u16(value & 0xFFFF);
		}

		builder& tag(const char (&text)[5])
		{
			return this->text(text);
		}

		builder& text(const std::string& four_letters)
		{
			for (int i = 0; i < 4; ++i) m_bytes.push_back(static_cast<std::byte>(four_letters[i]));
			return *this;
		}

		builder& append(const bytes& other)
		{
			m_bytes.insert(m_bytes.end(), other.begin(), other.end());
			return *this;
		}

		std::size_t size() const { return m_bytes.size(); }

		void patch_u16(std::size_t at, std::uint32_t value)
		{
			m_bytes[at] = static_cast<std::byte>((value >> 8) & 0xFF);
			m_bytes[at + 1] = static_cast<std::byte>(value & 0xFF);
		}

		bytes take() { return std::move(m_bytes); }

	private:
		bytes m_bytes;
	};

	struct pair_value
	{
		std::uint32_t right;
		int value;
	};

	bytes coverage_list(const std::vector<std::uint32_t>& glyphs)
	{
		builder b;
		b.u16(1).u16(static_cast<std::uint32_t>(glyphs.size()));
		for (const std::uint32_t glyph : glyphs) b.u16(glyph);
		return b.take();
	}

	struct glyph_range
	{
		std::uint32_t first;
		std::uint32_t last;
		std::uint32_t value;
	};

	bytes coverage_ranges(const std::vector<glyph_range>& ranges)
	{
		builder b;
		b.u16(2).u16(static_cast<std::uint32_t>(ranges.size()));
		for (const glyph_range& range : ranges) b.u16(range.first).u16(range.last).u16(range.value);
		return b.take();
	}

	bytes class_def_array(std::uint32_t start, const std::vector<std::uint32_t>& classes)
	{
		builder b;
		b.u16(1).u16(start).u16(static_cast<std::uint32_t>(classes.size()));
		for (const std::uint32_t value : classes) b.u16(value);
		return b.take();
	}

	bytes class_def_ranges(const std::vector<glyph_range>& ranges)
	{
		builder b;
		b.u16(2).u16(static_cast<std::uint32_t>(ranges.size()));
		for (const glyph_range& range : ranges) b.u16(range.first).u16(range.last).u16(range.value);
		return b.take();
	}

	// PairPos format 1, x advance only; the offsets of the pair sets and of the coverage are worked out here.
	bytes pair_pos_1(const bytes& coverage, const std::vector<std::vector<pair_value>>& sets)
	{
		builder b;
		b.u16(1).u16(0).u16(4).u16(0).u16(static_cast<std::uint32_t>(sets.size()));
		const std::size_t offsets_at = b.size();
		for (std::size_t i = 0; i < sets.size(); ++i) b.u16(0);
		for (std::size_t i = 0; i < sets.size(); ++i) {
			b.patch_u16(offsets_at + 2 * i, static_cast<std::uint32_t>(b.size()));
			b.u16(static_cast<std::uint32_t>(sets[i].size()));
			for (const pair_value& pair : sets[i]) b.u16(pair.right).s16(pair.value);
		}
		b.patch_u16(2, static_cast<std::uint32_t>(b.size()));
		b.append(coverage);
		return b.take();
	}

	bytes pair_pos_2(const bytes& coverage, const bytes& left_classes, const bytes& right_classes, std::uint32_t left_count, std::uint32_t right_count,
		const std::vector<int>& matrix)
	{
		builder b;
		b.u16(2).u16(0).u16(4).u16(0).u16(0).u16(0).u16(left_count).u16(right_count);
		for (const int value : matrix) b.s16(value);
		b.patch_u16(2, static_cast<std::uint32_t>(b.size()));
		b.append(coverage);
		b.patch_u16(8, static_cast<std::uint32_t>(b.size()));
		b.append(left_classes);
		b.patch_u16(10, static_cast<std::uint32_t>(b.size()));
		b.append(right_classes);
		return b.take();
	}

	bytes extension(std::uint32_t type, const bytes& inner)
	{
		builder b;
		b.u16(1).u16(type).u32(8).append(inner);
		return b.take();
	}

	bytes lookup(std::uint32_t type, const std::vector<bytes>& subtables)
	{
		builder b;
		b.u16(type).u16(0).u16(static_cast<std::uint32_t>(subtables.size()));
		const std::size_t offsets_at = b.size();
		for (std::size_t i = 0; i < subtables.size(); ++i) b.u16(0);
		for (std::size_t i = 0; i < subtables.size(); ++i) {
			b.patch_u16(offsets_at + 2 * i, static_cast<std::uint32_t>(b.size()));
			b.append(subtables[i]);
		}
		return b.take();
	}

	struct feature
	{
		std::string tag;
		std::vector<std::uint32_t> lookups;
	};

	// A GPOS table: an empty ScriptList, the features, the lookups. Where each part starts is worked out here.
	bytes gpos(const std::vector<feature>& features, const std::vector<bytes>& lookups)
	{
		builder b;
		b.u16(1).u16(0).u16(10).u16(12).u16(0);
		b.u16(0);
		const std::size_t feature_list = b.size();
		b.u16(static_cast<std::uint32_t>(features.size()));
		const std::size_t records_at = b.size();
		for (const feature& f : features) {
			b.text(f.tag).u16(0);
		}
		for (std::size_t i = 0; i < features.size(); ++i) {
			b.patch_u16(records_at + 6 * i + 4, static_cast<std::uint32_t>(b.size() - feature_list));
			b.u16(0).u16(static_cast<std::uint32_t>(features[i].lookups.size()));
			for (const std::uint32_t index : features[i].lookups) b.u16(index);
		}
		b.patch_u16(8, static_cast<std::uint32_t>(b.size()));
		const std::size_t lookup_list = b.size();
		b.u16(static_cast<std::uint32_t>(lookups.size()));
		const std::size_t offsets_at = b.size();
		for (std::size_t i = 0; i < lookups.size(); ++i) b.u16(0);
		for (std::size_t i = 0; i < lookups.size(); ++i) {
			b.patch_u16(offsets_at + 2 * i, static_cast<std::uint32_t>(b.size() - lookup_list));
			b.append(lookups[i]);
		}
		return b.take();
	}

	struct kern_pair
	{
		std::uint32_t left;
		std::uint32_t right;
		int value;
	};

	// One `kern` table with format 0 subtables; `coverage` is the 16 bits of each subtable's coverage field (0x0001: horizontal, 0x0008: override).
	bytes kern_table(const std::vector<std::pair<std::uint32_t, std::vector<kern_pair>>>& subtables)
	{
		builder b;
		b.u16(0).u16(static_cast<std::uint32_t>(subtables.size()));
		for (const auto& [coverage, pairs] : subtables) {
			b.u16(0).u16(static_cast<std::uint32_t>(14 + 6 * pairs.size())).u16(coverage);
			b.u16(static_cast<std::uint32_t>(pairs.size())).u16(0).u16(0).u16(0);
			for (const kern_pair& pair : pairs) b.u16(pair.left).u16(pair.right).s16(pair.value);
		}
		return b.take();
	}

	std::vector<std::uint32_t> glyphs_1_to_4{ 1, 2, 3, 4 };

	fnt::kerning_read read_tables(const bytes& kern, const bytes& gpos_table, const std::vector<std::uint32_t>& glyphs, std::uint32_t glyph_count = 100)
	{
		return fnt::read_kerning(kern, gpos_table, glyphs, glyph_count);
	}

	fnt::kerning_read read_gpos(const bytes& table, const std::vector<std::uint32_t>& glyphs = glyphs_1_to_4)
	{
		return read_tables({}, table, glyphs);
	}

	std::vector<std::vector<int>> as_triples(const fnt::kerning_read& read)
	{
		std::vector<std::vector<int>> triples;
		for (const rnd::kerning_pair& pair : read.pairs) {
			triples.push_back({ static_cast<int>(pair.left), static_cast<int>(pair.right), pair.value });
		}
		return triples;
	}

	using triples = std::vector<std::vector<int>>;
}

BOOST_AUTO_TEST_SUITE(FntKerning)

BOOST_AUTO_TEST_CASE(PairPosFormat1_GivesTheValuesOfTheAskedGlyphsOnly)
{
	const bytes table = gpos({ { "kern", { 0 } } },
		{ lookup(2, { pair_pos_1(coverage_list({ 1, 2 }), { { { 2, -50 }, { 3, -30 }, { 70, 99 } }, { { 1, 10 } } }) }) });
	const fnt::kerning_read read = read_gpos(table, { 1, 2, 3 });
	BOOST_TEST(!read.left_out);
	BOOST_CHECK((as_triples(read) == triples{ { 1, 2, -50 }, { 1, 3, -30 }, { 2, 1, 10 } }));
}

BOOST_AUTO_TEST_CASE(PairPosFormat2_GivesTheValuesOfTheClassesOfTheGlyphs)
{
	// Left classes: glyph 1 -> 1, glyph 2 -> 2. Right classes: glyph 3 -> 1, glyph 4 -> 2; the glyphs 1 and 2 are class 0 on the right.
	const bytes table = gpos({ { "kern", { 0 } } },
		{ lookup(2, { pair_pos_2(coverage_ranges({ { 1, 2, 0 } }), class_def_array(1, { 1, 2 }), class_def_ranges({ { 3, 3, 1 }, { 4, 4, 2 } }),
			3, 3, { 0, 0, 0, 0, -40, -60, 0, 15, 0 }) }) });
	const fnt::kerning_read read = read_gpos(table);
	BOOST_TEST(!read.left_out);
	BOOST_CHECK((as_triples(read) == triples{ { 1, 3, -40 }, { 1, 4, -60 }, { 2, 3, 15 } }));
}

BOOST_AUTO_TEST_CASE(AnExtensionLookup_IsReadLikeItsSubtable)
{
	const bytes table = gpos({ { "kern", { 0 } } },
		{ lookup(9, { extension(2, pair_pos_1(coverage_list({ 1 }), { { { 2, -50 } } })) }) });
	const fnt::kerning_read read = read_gpos(table);
	BOOST_TEST(!read.left_out);
	BOOST_CHECK((as_triples(read) == triples{ { 1, 2, -50 } }));
}

BOOST_AUTO_TEST_CASE(TheFirstSubtableThatHasThePairWins_AndItsZeroToo)
{
	const bytes first = pair_pos_1(coverage_list({ 1 }), { { { 2, -50 }, { 4, 0 } } });
	const bytes second = pair_pos_1(coverage_list({ 1 }), { { { 2, -10 }, { 3, -20 }, { 4, -5 } } });
	const fnt::kerning_read read = read_gpos(gpos({ { "kern", { 0, 1 } } }, { lookup(2, { first }), lookup(2, { second }) }));
	BOOST_TEST(!read.left_out);
	BOOST_CHECK((as_triples(read) == triples{ { 1, 2, -50 }, { 1, 3, -20 } }));
}

BOOST_AUTO_TEST_CASE(OnlyTheKernFeatureIsRead_AndALookupOfAnotherTypeIsLeftAlone)
{
	const bytes pairs = pair_pos_1(coverage_list({ 1 }), { { { 2, -50 } } });
	fnt::kerning_read read = read_gpos(gpos({ { "liga", { 0 } } }, { lookup(2, { pairs }) }));
	BOOST_TEST(!read.left_out);
	BOOST_TEST(read.pairs.empty());

	read = read_gpos(gpos({ { "kern", { 0, 1 } } }, { lookup(1, { bytes(8, std::byte{ 0 }) }), lookup(2, { pairs }) }));
	BOOST_TEST(!read.left_out);
	BOOST_CHECK((as_triples(read) == triples{ { 1, 2, -50 } }));
}

BOOST_AUTO_TEST_CASE(ASubtableWithAnotherValueFormat_IsNotRead)
{
	bytes pairs = pair_pos_1(coverage_list({ 1 }), { { { 2, -50 } } });
	pairs[5] = std::byte{ 0x05 };
	const fnt::kerning_read read = read_gpos(gpos({ { "kern", { 0 } } }, { lookup(2, { pairs }) }));
	BOOST_TEST(!read.left_out);
	BOOST_TEST(read.pairs.empty());
}

BOOST_AUTO_TEST_CASE(AKernTable_GivesItsHorizontalFormat0PairsOfTheAskedGlyphs_AndGposIsLeftAlone)
{
	const bytes kern = kern_table({ { 0x0001, { { 1, 2, -50 }, { 1, 3, -30 }, { 90, 2, 7 }, { 2, 1, 10 } } },
		{ 0x0000, { { 1, 4, 99 } } }, { 0x0101, { { 1, 4, 98 } } } });
	const bytes unused_gpos = gpos({ { "kern", { 0 } } }, { lookup(2, { pair_pos_1(coverage_list({ 1 }), { { { 4, -1 } } }) }) });
	const fnt::kerning_read read = read_tables(kern, unused_gpos, { 1, 2, 3 });
	BOOST_TEST(!read.left_out);
	BOOST_CHECK((as_triples(read) == triples{ { 1, 2, -50 }, { 1, 3, -30 }, { 2, 1, 10 } }));
}

BOOST_AUTO_TEST_CASE(TheValuesOfTwoKernSubtablesAdd_AnOverrideReplaces)
{
	const bytes added = kern_table({ { 0x0001, { { 1, 2, -50 } } }, { 0x0001, { { 1, 2, -10 }, { 1, 3, 20 } } } });
	BOOST_CHECK((as_triples(read_tables(added, {}, { 1, 2, 3 })) == triples{ { 1, 2, -60 }, { 1, 3, 20 } }));
	const bytes replaced = kern_table({ { 0x0001, { { 1, 2, -50 } } }, { 0x0009, { { 1, 2, -10 } } } });
	BOOST_CHECK((as_triples(read_tables(replaced, {}, { 1, 2, 3 })) == triples{ { 1, 2, -10 } }));
}

BOOST_AUTO_TEST_CASE(AFontWithNoKerningTable_HasNoPairs_AndIsNotDamaged)
{
	const fnt::kerning_read read = read_tables({}, {}, glyphs_1_to_4);
	BOOST_TEST(!read.left_out);
	BOOST_TEST(read.pairs.empty());
}

BOOST_AUTO_TEST_CASE(ADamagedGposTable_IsLeftOutWholeAndGivesNoPairs)
{
	const bytes coverage = coverage_list({ 1, 2 });
	const bytes classes_of_glyph_1 = class_def_array(1, { 5, 1 });
	const bytes classes_of_glyph_1_ok = class_def_array(1, { 1, 2 });
	const bytes small_right = class_def_array(3, { 1, 2 });
	const bytes huge_right = class_def_array(3, { 7, 2 });

	struct damaged
	{
		const char* what;
		bytes table;
	};
	std::vector<damaged> cases;
	cases.push_back({ "a class of the left glyph past the class count",
		gpos({ { "kern", { 0 } } }, { lookup(2, { pair_pos_2(coverage, classes_of_glyph_1, small_right, 3, 3, std::vector<int>(9, 1)) }) }) });
	cases.push_back({ "a class of the right glyph past the class count",
		gpos({ { "kern", { 0 } } }, { lookup(2, { pair_pos_2(coverage, classes_of_glyph_1_ok, huge_right, 3, 3, std::vector<int>(9, 1)) }) }) });
	cases.push_back({ "a class matrix larger than the table",
		gpos({ { "kern", { 0 } } }, { lookup(2, { pair_pos_2(coverage, classes_of_glyph_1_ok, small_right, 65535, 65535, std::vector<int>(9, 1)) }) }) });
	cases.push_back({ "a coverage index past the pair set count",
		gpos({ { "kern", { 0 } } }, { lookup(2, { pair_pos_1(coverage_list({ 1, 2, 3 }), { { { 2, -50 } } }) }) }) });
	cases.push_back({ "a lookup index past the lookup count",
		gpos({ { "kern", { 3 } } }, { lookup(2, { pair_pos_1(coverage, { { { 2, -50 } }, { { 1, 1 } } }) }) }) });
	cases.push_back({ "a PairPos format that does not exist",
		[&] {
			bytes pairs = pair_pos_1(coverage, { { { 2, -50 } }, { { 1, 1 } } });
			pairs[1] = std::byte{ 3 };
			return gpos({ { "kern", { 0 } } }, { lookup(2, { pairs }) });
		}() });
	cases.push_back({ "a coverage format that does not exist",
		[&] {
			bytes pairs = pair_pos_1(coverage, { { { 2, -50 } }, { { 1, 1 } } });
			const std::size_t coverage_at = (std::to_integer<std::size_t>(pairs[2]) << 8) | std::to_integer<std::size_t>(pairs[3]);
			pairs[coverage_at + 1] = std::byte{ 9 };
			return gpos({ { "kern", { 0 } } }, { lookup(2, { pairs }) });
		}() });
	cases.push_back({ "a pair set with more pairs than the table has",
		[&] {
			bytes pairs = pair_pos_1(coverage, { { { 2, -50 } }, { { 1, 1 } } });
			const std::size_t set_at = (std::to_integer<std::size_t>(pairs[10]) << 8) | std::to_integer<std::size_t>(pairs[11]);
			pairs[set_at] = std::byte{ 0xFF };
			pairs[set_at + 1] = std::byte{ 0xFF };
			return gpos({ { "kern", { 0 } } }, { lookup(2, { pairs }) });
		}() });
	cases.push_back({ "a subtable offset past the table",
		[&] {
			bytes lookup_bytes = lookup(2, { pair_pos_1(coverage, { { { 2, -50 } }, { { 1, 1 } } }) });
			lookup_bytes[6] = std::byte{ 0xFF };
			lookup_bytes[7] = std::byte{ 0xFF };
			return gpos({ { "kern", { 0 } } }, { lookup_bytes });
		}() });
	cases.push_back({ "an extension offset past the table",
		[&] {
			bytes extended = extension(2, pair_pos_1(coverage, { { { 2, -50 } }, { { 1, 1 } } }));
			extended[4] = std::byte{ 0x7F };
			return gpos({ { "kern", { 0 } } }, { lookup(9, { extended }) });
		}() });
	cases.push_back({ "a version that is not 1",
		[&] {
			bytes table = gpos({ { "kern", { 0 } } }, { lookup(2, { pair_pos_1(coverage, { { { 2, -50 } }, { { 1, 1 } } }) }) });
			table[1] = std::byte{ 2 };
			return table;
		}() });
	cases.push_back({ "a table shorter than its header", bytes(3, std::byte{ 1 }) });
	cases.push_back({ "a feature list offset past the table",
		[&] {
			bytes table = gpos({ { "kern", { 0 } } }, { lookup(2, { pair_pos_1(coverage, { { { 2, -50 } }, { { 1, 1 } } }) }) });
			table[6] = std::byte{ 0xFF };
			table[7] = std::byte{ 0xFF };
			return table;
		}() });

	for (const damaged& one : cases) {
		const fnt::kerning_read read = read_gpos(one.table);
		BOOST_TEST(read.left_out, one.what);
		BOOST_TEST(read.pairs.empty(), one.what);
	}
}

BOOST_AUTO_TEST_CASE(ManyFeaturesThatNameTheSameHugeLookupListAgain_AreStoppedByTheStepLimit)
{
	// The most features whose records leave room, below 64 KiB, for the feature table that all of them point to (an offset is 16 bits);
	// that table names lookup 0 65535 times: 10922 * 65535 visits.
	constexpr int features = 10922;
	builder b;
	b.u16(1).u16(0).u16(10).u16(0).u16(12).u16(0);
	b.u16(1).u16(4).append(lookup(2, { pair_pos_1(coverage_list({ 1 }), { { { 2, -50 } } }) }));
	b.patch_u16(6, static_cast<std::uint32_t>(b.size()));
	const std::size_t feature_list = b.size();
	b.u16(features);
	const std::size_t records_at = b.size();
	for (int i = 0; i < features; ++i) b.tag("kern").u16(0);
	const std::size_t feature_table = b.size() - feature_list;
	BOOST_REQUIRE(feature_table <= 0xFFFF);
	for (int i = 0; i < features; ++i) b.patch_u16(records_at + 6 * i + 4, static_cast<std::uint32_t>(feature_table));
	b.u16(0).u16(65535);
	for (int i = 0; i < 65535; ++i) b.u16(0);

	const fnt::kerning_read read = read_gpos(b.take());
	BOOST_TEST(read.left_out);
	BOOST_TEST(read.pairs.empty());
}

BOOST_AUTO_TEST_CASE(AKernSubtableOfTenThousandPairs_IsReadInBoundedTime)
{
	std::vector<kern_pair> pairs;
	for (std::uint32_t i = 0; i < 10000; ++i) pairs.push_back({ 1000 + i, 2000 + i / 2, 1 });
	pairs[5000] = { 1, 2, -7 };
	const bytes kern = kern_table({ { 0x0001, pairs } });

	const fnt::kerning_read read = read_tables(kern, {}, glyphs_1_to_4, 70000);
	BOOST_TEST(!read.left_out);
	BOOST_CHECK((as_triples(read) == triples{ { 1, 2, -7 } }));
}

BOOST_AUTO_TEST_CASE(AKernPairCountLargerThanTheSubtableHolds_IsCutToWhatItHolds)
{
	bytes kern = kern_table({ { 0x0001, { { 1, 2, -7 }, { 2, 3, 4 } } } });
	kern[10] = std::byte{ 0xFF };
	kern[11] = std::byte{ 0xFF };
	const fnt::kerning_read read = read_tables(kern, {}, { 1, 2, 3 });
	BOOST_TEST(!read.left_out);
	BOOST_CHECK((as_triples(read) == triples{ { 1, 2, -7 }, { 2, 3, 4 } }));
}

BOOST_AUTO_TEST_CASE(MoreGlyphsThanTheCharsetLimit_AreLeftOut)
{
	std::vector<std::uint32_t> glyphs;
	for (std::uint32_t i = 0; i < rnd::k_max_charset_codepoints + 1; ++i) glyphs.push_back(i);
	const fnt::kerning_read read = read_tables({}, {}, glyphs, 5000);
	BOOST_TEST(read.left_out);
}

std::vector<std::uint32_t> first_glyphs(std::uint32_t count)
{
	std::vector<std::uint32_t> glyphs(count);
	for (std::uint32_t i = 0; i < count; ++i) glyphs[i] = i;
	return glyphs;
}

BOOST_AUTO_TEST_CASE(ManyPairPosFormat1SubtablesOfAHugeCoverage_AreStoppedByTheStepLimit)
{
	// 5000 subtables of 10 bytes in one lookup, each with the same Coverage of 63488 glyphs that is none of the 2048 asked for: each costs
	// a search of the coverage per asked glyph (2048 * 17 steps), which is what the real reads are.
	constexpr int subtables = 5000;
	std::vector<std::uint32_t> covered;
	for (std::uint32_t glyph = 2048; glyph < 65536; ++glyph) covered.push_back(glyph);

	builder lookup_bytes;
	lookup_bytes.u16(2).u16(0).u16(subtables);
	const std::size_t offsets_at = lookup_bytes.size();
	for (int i = 0; i < subtables; ++i) lookup_bytes.u16(0);
	std::vector<std::size_t> starts;
	for (int i = 0; i < subtables; ++i) {
		lookup_bytes.patch_u16(offsets_at + 2 * i, static_cast<std::uint32_t>(lookup_bytes.size()));
		starts.push_back(lookup_bytes.size());
		lookup_bytes.u16(1).u16(0).u16(4).u16(0).u16(0);
	}
	const std::size_t coverage_at = lookup_bytes.size();
	for (int i = 0; i < subtables; ++i) lookup_bytes.patch_u16(starts[i] + 2, static_cast<std::uint32_t>(coverage_at - starts[i]));
	lookup_bytes.append(coverage_list(covered));
	BOOST_REQUIRE(coverage_at < 0xFFFF);

	const fnt::kerning_read read = read_tables({}, gpos({ { "kern", { 0 } } }, { lookup_bytes.take() }), first_glyphs(2048), 65536);
	BOOST_TEST(read.left_out);
	BOOST_TEST(read.pairs.empty());
}

BOOST_AUTO_TEST_CASE(AClassPairTableThatWouldGiveMoreThanTheLimitOfPairs_IsLeftOut)
{
	// Every glyph in class 1 on both sides, the one non-zero value of a 2x2 matrix: 2048 * 2048 pairs of -5.
	const bytes everything = coverage_ranges({ { 0, 65535, 0 } });
	const bytes class_1 = class_def_ranges({ { 0, 65535, 1 } });
	const bytes table = gpos({ { "kern", { 0 } } }, { lookup(2, { pair_pos_2(everything, class_1, class_1, 2, 2, { 0, 0, 0, -5 }) }) });
	const fnt::kerning_read read = read_tables({}, table, first_glyphs(2048), 2048);
	BOOST_TEST(read.left_out);
	BOOST_TEST(read.pairs.empty());

	const fnt::kerning_read few = read_tables({}, table, first_glyphs(500), 2048);
	BOOST_TEST(!few.left_out);
	BOOST_TEST(few.pairs.size() == 500u * 500u);
}

BOOST_AUTO_TEST_CASE(AGlyphPastTheGlyphCount_IsIgnoredInTheAskedGlyphsAndInTheTables)
{
	const bytes table = gpos({ { "kern", { 0 } } },
		{ lookup(2, { pair_pos_1(coverage_list({ 1, 200 }), { { { 2, -5 }, { 200, 9 } }, { { 1, 3 } } }) }) });
	const fnt::kerning_read read = read_tables({}, table, { 1, 2, 200 }, 100);
	BOOST_TEST(!read.left_out);
	BOOST_CHECK((as_triples(read) == triples{ { 1, 2, -5 } }));

	const bytes kern = kern_table({ { 0x0001, { { 1, 2, -5 }, { 1, 200, 9 }, { 200, 1, 3 } } } });
	BOOST_CHECK((as_triples(read_tables(kern, {}, { 1, 2, 200 }, 100)) == triples{ { 1, 2, -5 } }));
	BOOST_TEST(read_tables(kern, {}, { 1, 2, 200 }, 0).pairs.empty());
}

BOOST_AUTO_TEST_CASE(ACoverageOfRanges_WithAnEmptyRangeOrAHugeStartIndex_IsReadAsFreeTypeReadsIt)
{
	// A range with start > end covers nothing.
	const bytes empty_range = gpos({ { "kern", { 0 } } },
		{ lookup(2, { pair_pos_2(coverage_ranges({ { 5, 1, 0 } }), class_def_array(1, { 1, 1 }), class_def_array(3, { 1, 1 }), 2, 2, { 0, 0, 0, -9 }) }) });
	fnt::kerning_read read = read_gpos(empty_range);
	BOOST_TEST(!read.left_out);
	BOOST_TEST(read.pairs.empty());

	// In a format 2 subtable the coverage index is not used: a huge start index is no matter.
	const bytes huge_start = gpos({ { "kern", { 0 } } },
		{ lookup(2, { pair_pos_2(coverage_ranges({ { 1, 10, 65535 } }), class_def_array(1, { 1, 1 }), class_def_array(3, { 1, 1 }), 2, 2, { 0, 0, 0, -9 }) }) });
	read = read_gpos(huge_start);
	BOOST_TEST(!read.left_out);
	BOOST_CHECK((as_triples(read) == triples{ { 1, 3, -9 }, { 1, 4, -9 }, { 2, 3, -9 }, { 2, 4, -9 } }));

	// In a format 1 subtable it is the index of a pair set, and one past the pair sets is damage.
	const bytes past_the_sets = gpos({ { "kern", { 0 } } },
		{ lookup(2, { pair_pos_1(coverage_ranges({ { 1, 10, 65535 } }), { { { 2, -5 } } }) }) });
	BOOST_TEST(read_gpos(past_the_sets).left_out);
}

BOOST_AUTO_TEST_CASE(AClassDefOfFormat1_ThatEndsPastTheLastGlyph_IsReadWithoutOverflow)
{
	// The classes of the glyphs 65530 to 65549: past 65535 there is no glyph, the 16-bit start plus the count must not wrap.
	const std::vector<std::uint32_t> classes(20, 1);
	const bytes table = gpos({ { "kern", { 0 } } },
		{ lookup(2, { pair_pos_2(coverage_list({ 65534, 65535 }), class_def_array(65530, classes), class_def_array(65530, classes), 2, 2, { 0, 0, 0, -9 }) }) });
	const fnt::kerning_read read = read_tables({}, table, { 1, 65534, 65535 }, 65536);
	BOOST_TEST(!read.left_out);
	BOOST_CHECK((as_triples(read) == triples{ { 65534, 65534, -9 }, { 65534, 65535, -9 }, { 65535, 65534, -9 }, { 65535, 65535, -9 } }));
}

BOOST_AUTO_TEST_CASE(ACoveredLeftGlyphOfClass0_UsesRow0_AndARightGlyphOfClass0IsSkipped)
{
	// Glyph 1 is covered and in no class on the left (class 0, row 0); only glyph 3 is in a class on the right (column 1).
	const bytes table = gpos({ { "kern", { 0 } } },
		{ lookup(2, { pair_pos_2(coverage_list({ 1 }), class_def_array(2, { 1 }), class_def_array(3, { 1 }), 2, 2, { 0, -33, 0, 0 }) }) });
	const fnt::kerning_read read = read_gpos(table);
	BOOST_TEST(!read.left_out);
	BOOST_CHECK((as_triples(read) == triples{ { 1, 3, -33 } }));
}

BOOST_AUTO_TEST_CASE(AKernTableWithNoUsableSubtable_FallsBackToGpos)
{
	// The subtable is declared 10 bytes long (at most 14 is no subtable), and a format 2 one is not read.
	builder short_subtable;
	short_subtable.u16(0).u16(1).u16(0).u16(10).u16(0x0001).u16(0).u16(0);
	const bytes gpos_table = gpos({ { "kern", { 0 } } }, { lookup(2, { pair_pos_1(coverage_list({ 1 }), { { { 2, -50 } } }) }) });
	fnt::kerning_read read = read_tables(short_subtable.take(), gpos_table, glyphs_1_to_4);
	BOOST_TEST(!read.left_out);
	BOOST_CHECK((as_triples(read) == triples{ { 1, 2, -50 } }));

	read = read_tables(kern_table({ { 0x0201, { { 1, 2, 7 } } } }), gpos_table, glyphs_1_to_4);
	BOOST_CHECK((as_triples(read) == triples{ { 1, 2, -50 } }));
}

BOOST_AUTO_TEST_CASE(AnExtensionThatPointsToAnExtension_IsNotRead)
{
	const bytes table = gpos({ { "kern", { 0 } } },
		{ lookup(9, { extension(9, extension(2, pair_pos_1(coverage_list({ 1 }), { { { 2, -50 } } }))) }) });
	const fnt::kerning_read read = read_gpos(table);
	BOOST_TEST(!read.left_out);
	BOOST_TEST(read.pairs.empty());
}

BOOST_AUTO_TEST_CASE(EveryStrictPrefixOfAValidGposTable_IsLeftOut_AndTheWholeTableIsRead)
{
	const bytes pairs_1 = pair_pos_1(coverage_list({ 1, 2 }), { { { 2, -50 }, { 3, -30 } }, { { 1, 10 } } });
	const bytes pairs_2 = pair_pos_2(coverage_ranges({ { 1, 2, 0 } }), class_def_array(1, { 1, 2 }), class_def_ranges({ { 3, 3, 1 }, { 4, 4, 2 } }), 3, 3,
		{ 0, 0, 0, 0, -40, -60, 0, 15, 0 });
	const bytes table = gpos({ { "kern", { 0, 1 } } }, { lookup(2, { pairs_1 }), lookup(9, { extension(2, pairs_2) }) });

	const fnt::kerning_read whole = read_gpos(table);
	BOOST_TEST(!whole.left_out);
	BOOST_CHECK((as_triples(whole) == triples{ { 1, 2, -50 }, { 1, 3, -30 }, { 1, 4, -60 }, { 2, 1, 10 }, { 2, 3, 15 } }));
	// An empty table is no table: it is not damage.
	for (std::size_t length = 1; length < table.size(); ++length) {
		const bytes prefix(table.begin(), table.begin() + static_cast<std::ptrdiff_t>(length));
		const fnt::kerning_read read = read_gpos(prefix);
		BOOST_REQUIRE_MESSAGE(read.left_out && read.pairs.empty(), "the first " << length << " of " << table.size() << " bytes");
	}
}

BOOST_AUTO_TEST_SUITE_END()
