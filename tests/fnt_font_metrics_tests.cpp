#include <snk/font_rasterizer/fnt_font_metrics.h>

#include <boost/test/unit_test.hpp>

#include <algorithm>
#include <chrono>
#include <optional>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// #1652: the metrics table of the shipped Noto Sans, read by FreeType 2.13.3; its kerning is read from the GPOS table by fnt::read_kerning (FreeType's own GPOS kerning is off).

namespace
{
	std::vector<std::byte> read_font(const char* file)
	{
		const std::filesystem::path path = std::filesystem::path(SNK_CORE_RES_DIR) / "fonts" / file;
		std::ifstream stream(path, std::ios::binary);
		BOOST_REQUIRE_MESSAGE(stream.good(), path.string());
		const std::vector<char> chars((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
		std::vector<std::byte> bytes(chars.size());
		for (std::size_t i = 0; i < chars.size(); ++i) {
			bytes[i] = static_cast<std::byte>(chars[i]);
		}
		return bytes;
	}

	const std::vector<rnd::codepoint_range>& default_charset()
	{
		static const std::vector<rnd::codepoint_range> ranges{ { 0x20, 0x7E }, { 0xA0, 0xFF }, { 0x400, 0x4FF }, { 0x2011, 0x2011 }, { 0x2013, 0x2014 },
			{ 0x2019, 0x2019 }, { 0x201C, 0x201E }, { 0x2026, 0x2026 }, { 0x202F, 0x202F }, { 0x2116, 0x2116 }, { 0xFFFD, 0xFFFD } };
		return ranges;
	}

	int kerning(const rnd::font_metrics_table& table, char32_t left, char32_t right)
	{
		return table.kerning_of(table.glyph_of(left), table.glyph_of(right));
	}
}

BOOST_AUTO_TEST_SUITE(FntFontMetrics)

BOOST_AUTO_TEST_CASE(NotoSans_HasTheMetricsOfItsFile)
{
	const auto start = std::chrono::steady_clock::now();
	const auto regular = fnt::build_font_metrics(read_font("NotoSans-Regular.ttf"), 0, default_charset());
	const auto bold = fnt::build_font_metrics(read_font("NotoSans-Bold.ttf"), 0, default_charset());
	const double milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
	// The time of the two tables, recorded in the issue (#1652); it does not decide the result.
	BOOST_TEST_MESSAGE("font metrics table of Noto Sans Regular and Bold: " << milliseconds << " ms together");
	BOOST_REQUIRE(regular);
	BOOST_REQUIRE(bold);
	for (const auto* table : { &*regular, &*bold }) {
		BOOST_TEST(table->units_per_em == 1000u);
		BOOST_TEST(table->glyphs.size() == 3884u);
		BOOST_TEST(table->ascent == 1069);
		BOOST_TEST(table->descent == -293);
		BOOST_TEST(table->line_gap == 0);
		BOOST_TEST(table->cmap.size() == 2965u);
		BOOST_TEST(!table->kerning.empty());
	}
	// The same glyph is the same index in both files; its advance is the font's.
	BOOST_TEST(regular->glyph_of(U'A') == 36u);
	BOOST_TEST(bold->glyph_of(U'A') == 36u);
	BOOST_TEST(regular->glyph(36)->advance == 639u);
	BOOST_TEST(bold->glyph(36)->advance == 692u);
	BOOST_TEST(regular->glyph_of(U'ё') != 0u);
	BOOST_TEST(regular->glyph_of(U'\u4E2D') == 0u);
}

BOOST_AUTO_TEST_CASE(Kerning_IsWhatFreeTypeAnsweredForTheGposOfNotoSans)
{
	// The exact values FreeType 2.13.3 gave with its GPOS kerning on (measured in CI before fnt::read_kerning replaced it), in font units (1000 per em).
	// "AV" and "To" are kerned alike in both weights, the Cyrillic "Tu" differs, "Lya" has no pair (0: a pair of the font, not a gap in the table).
	const auto regular = fnt::build_font_metrics(read_font("NotoSans-Regular.ttf"), 0, default_charset());
	const auto bold = fnt::build_font_metrics(read_font("NotoSans-Bold.ttf"), 0, default_charset());
	BOOST_REQUIRE(regular);
	BOOST_REQUIRE(bold);
	BOOST_TEST(kerning(*regular, U'A', U'V') == -40);
	BOOST_TEST(kerning(*regular, U'T', U'o') == -70);
	BOOST_TEST(kerning(*regular, U'Т', U'у') == -20);
	BOOST_TEST(kerning(*regular, U'Л', U'я') == 0);
	BOOST_TEST(kerning(*bold, U'A', U'V') == -40);
	BOOST_TEST(kerning(*bold, U'T', U'o') == -70);
	BOOST_TEST(kerning(*bold, U'Т', U'у') == -8);
	BOOST_TEST(kerning(*bold, U'Л', U'я') == 0);
	// No pair for a space.
	BOOST_TEST(kerning(*regular, U' ', U'A') == 0);
	BOOST_TEST(regular->kerning.size() == 10928u);
	BOOST_TEST(bold->kerning.size() == 11022u);
	// Sorted by (left, right), as kerning_of needs.
	for (std::size_t i = 1; i < regular->kerning.size(); ++i) {
		const auto& before = regular->kerning[i - 1];
		const auto& now = regular->kerning[i];
		BOOST_REQUIRE(before.left < now.left || (before.left == now.left && before.right < now.right));
	}
}

BOOST_AUTO_TEST_CASE(Kerning_IsOnlyForTheCodepointsOfTheCharset_ButAdvanceIsForTheWholeFont)
{
	const std::vector<rnd::codepoint_range> latin{ { U'A', U'A' }, { U'V', U'V' } };
	const auto table = fnt::build_font_metrics(read_font("NotoSans-Regular.ttf"), 0, latin);
	BOOST_REQUIRE(table);
	BOOST_TEST(kerning(*table, U'A', U'V') == -40);
	BOOST_TEST(kerning(*table, U'T', U'o') == 0);
	BOOST_TEST(table->kerning.size() <= 4u);
	BOOST_TEST(table->glyph(table->glyph_of(U'T'))->advance == 556u);
	BOOST_TEST(table->glyphs.size() == 3884u);
}

BOOST_AUTO_TEST_CASE(NoTable_ForNoBytes_ForWhatIsNotAFont_ForAFaceThatIsNotThere)
{
	BOOST_TEST(!fnt::build_font_metrics({}, 0, default_charset()).has_value());
	const std::vector<std::byte> text{ std::byte{ 'n' }, std::byte{ 'o' }, std::byte{ 't' }, std::byte{ ' ' }, std::byte{ 'a' }, std::byte{ ' ' }, std::byte{ 'f' }, std::byte{ 'o' }, std::byte{ 'n' }, std::byte{ 't' } };
	BOOST_TEST(!fnt::build_font_metrics(text, 0, default_charset()).has_value());
	std::vector<std::byte> truncated = read_font("NotoSans-Regular.ttf");
	truncated.resize(64);
	BOOST_TEST(!fnt::build_font_metrics(truncated, 0, default_charset()).has_value());
	const std::vector<std::byte> whole = read_font("NotoSans-Regular.ttf");
	BOOST_TEST(!fnt::build_font_metrics(whole, 1, default_charset()).has_value());
	BOOST_TEST(!fnt::build_font_metrics(whole, 0xFFFFFFFFu, default_charset()).has_value());
}

namespace
{
	std::uint32_t read_be32(const std::vector<std::byte>& bytes, std::size_t at)
	{
		return (std::to_integer<std::uint32_t>(bytes[at]) << 24) | (std::to_integer<std::uint32_t>(bytes[at + 1]) << 16)
			| (std::to_integer<std::uint32_t>(bytes[at + 2]) << 8) | std::to_integer<std::uint32_t>(bytes[at + 3]);
	}

	// The offset and length of a table of the sfnt directory, found by its four-letter tag; 0, 0 when there is none.
	std::pair<std::size_t, std::size_t> table_of(const std::vector<std::byte>& bytes, std::string_view tag)
	{
		const std::size_t count = (std::to_integer<std::size_t>(bytes[4]) << 8) | std::to_integer<std::size_t>(bytes[5]);
		for (std::size_t i = 0; i < count; ++i) {
			const std::size_t record = 12 + i * 16;
			if (record + 16 > bytes.size()) break;
			if (std::equal(tag.begin(), tag.end(), reinterpret_cast<const char*>(bytes.data()) + record)) {
				return { read_be32(bytes, record + 8), read_be32(bytes, record + 12) };
			}
		}
		return { 0, 0 };
	}

	// What a damaged file gets: a table whose indices stay inside the font, or none. Under ASan the call itself is a test too.
	std::optional<rnd::font_metrics_table> build_damaged(const std::vector<std::byte>& bytes, const std::string& what)
	{
		auto table = fnt::build_font_metrics(bytes, 0, default_charset());
		if (table) {
			for (const rnd::kerning_pair& pair : table->kerning) {
				BOOST_REQUIRE_MESSAGE(pair.left < table->glyphs.size() && pair.right < table->glyphs.size(), what);
			}
			for (const rnd::cmap_entry& entry : table->cmap) {
				BOOST_REQUIRE_MESSAGE(entry.glyph < table->glyphs.size(), what);
			}
		}
		return table;
	}

	std::vector<std::byte> filled(const std::vector<std::byte>& font, std::size_t offset, std::size_t length, std::byte fill)
	{
		std::vector<std::byte> damaged = font;
		std::fill(damaged.begin() + static_cast<std::ptrdiff_t>(offset), damaged.begin() + static_cast<std::ptrdiff_t>(offset + length), fill);
		return damaged;
	}

	std::uint32_t u16_at(const std::vector<std::byte>& bytes, std::size_t at)
	{
		return (std::to_integer<std::uint32_t>(bytes[at]) << 8) | std::to_integer<std::uint32_t>(bytes[at + 1]);
	}

	// Where the FeatureTable of the first `kern` feature of the GPOS table starting at `gpos` is.
	std::size_t first_kern_feature_table(const std::vector<std::byte>& font, std::size_t gpos)
	{
		const std::size_t feature_list = gpos + u16_at(font, gpos + 6);
		const std::uint32_t count = u16_at(font, feature_list);
		for (std::uint32_t i = 0; i < count; ++i) {
			const std::size_t record = feature_list + 2 + 6 * i;
			if (font[record] == std::byte{ 'k' } && font[record + 1] == std::byte{ 'e' } && font[record + 2] == std::byte{ 'r' } && font[record + 3] == std::byte{ 'n' }) {
				return feature_list + u16_at(font, record + 4);
			}
		}
		return 0;
	}

	class be_bytes
	{
	public:
		be_bytes& u16(std::uint32_t value)
		{
			m_bytes.push_back(static_cast<std::byte>((value >> 8) & 0xFF));
			m_bytes.push_back(static_cast<std::byte>(value & 0xFF));
			return *this;
		}

		be_bytes& u8(std::uint32_t value)
		{
			m_bytes.push_back(static_cast<std::byte>(value & 0xFF));
			return *this;
		}

		be_bytes& i16(int value)
		{
			return u16(static_cast<std::uint16_t>(value));
		}

		be_bytes& u32(std::uint32_t value)
		{
			return u16(value >> 16).u16(value & 0xFFFF);
		}

		be_bytes& tag(const char* four_letters)
		{
			for (int i = 0; i < 4; ++i) m_bytes.push_back(static_cast<std::byte>(four_letters[i]));
			return *this;
		}

		be_bytes& zeros(std::size_t count)
		{
			m_bytes.insert(m_bytes.end(), count, std::byte{ 0 });
			return *this;
		}

		be_bytes& append(const std::vector<std::byte>& other)
		{
			m_bytes.insert(m_bytes.end(), other.begin(), other.end());
			return *this;
		}

		std::size_t size() const { return m_bytes.size(); }

		std::vector<std::byte> take() { return std::move(m_bytes); }

	private:
		std::vector<std::byte> m_bytes;
	};

	// A TrueType font made here: the glyphs 0 and 1 are the triangle (0,0) (100,0) (0,100); each glyph from 2 on is a composite of the
	// one before it, twice (the second shifted by 10), so glyph `levels + 1` is `levels` deep and costs 2^levels loads when every
	// component is loaded again. 'A' is the glyph at the top. Advance 120 everywhere. FreeType does not check the sums of the tables.
	std::vector<std::byte> composite_chain_font(std::uint32_t levels)
	{
		const std::uint32_t glyph_count = levels + 2;
		be_bytes glyf;
		std::vector<std::uint32_t> starts;
		for (std::uint32_t glyph = 0; glyph < glyph_count; ++glyph) {
			starts.push_back(static_cast<std::uint32_t>(glyf.size()));
			be_bytes one;
			if (glyph < 2) {
				one.i16(1).i16(0).i16(0).i16(100).i16(100).u16(2).u16(0);
				one.u8(1).u8(1).u8(1);
				one.i16(0).i16(100).i16(-100);
				one.i16(0).i16(0).i16(100);
			} else {
				one.i16(-1).i16(0).i16(0).i16(110).i16(100);
				one.u16(0x0023).u16(glyph - 1).i16(0).i16(0);
				one.u16(0x0003).u16(glyph - 1).i16(10).i16(0);
			}
			glyf.append(one.take());
			while (glyf.size() % 4 != 0) glyf.zeros(1);
		}
		starts.push_back(static_cast<std::uint32_t>(glyf.size()));

		be_bytes loca;
		for (const std::uint32_t start : starts) loca.u32(start);

		be_bytes hmtx;
		for (std::uint32_t glyph = 0; glyph < glyph_count; ++glyph) hmtx.u16(120).i16(0);

		be_bytes head;
		head.u32(0x00010000).u32(0x00010000).u32(0).u32(0x5F0F3CF5).u16(0).u16(1000).zeros(16);
		head.i16(0).i16(0).i16(110).i16(100).u16(0).u16(8).i16(2).i16(1).i16(0);

		be_bytes hhea;
		hhea.u32(0x00010000).i16(800).i16(-200).i16(0).u16(120).i16(0).i16(0).i16(110).i16(1).i16(0).i16(0).zeros(8).i16(0).u16(glyph_count);

		be_bytes maxp;
		maxp.u32(0x00010000).u16(glyph_count).u16(3).u16(1).u16(6).u16(2).u16(2).u16(0).u16(0).u16(0).u16(0).u16(0).u16(0).u16(2).u16(1);

		be_bytes cmap;
		cmap.u16(0).u16(1).u16(3).u16(1).u32(12);
		cmap.u16(4).u16(32).u16(0).u16(4).u16(4).u16(1).u16(0);
		cmap.u16(0x41).u16(0xFFFF).u16(0).u16(0x41).u16(0xFFFF);
		cmap.u16((glyph_count - 1 - 0x41) & 0xFFFF).u16(1).u16(0).u16(0);

		const std::vector<std::pair<const char*, std::vector<std::byte>>> tables{
			{ "cmap", cmap.take() }, { "glyf", glyf.take() }, { "head", head.take() }, { "hhea", hhea.take() },
			{ "hmtx", hmtx.take() }, { "loca", loca.take() }, { "maxp", maxp.take() } };
		be_bytes font;
		font.u32(0x00010000).u16(static_cast<std::uint32_t>(tables.size())).u16(64).u16(2).u16(48);
		std::size_t offset = 12 + 16 * tables.size();
		for (const auto& [name, bytes] : tables) {
			const std::size_t padded = (bytes.size() + 3) / 4 * 4;
			font.tag(name).u32(0).u32(static_cast<std::uint32_t>(offset)).u32(static_cast<std::uint32_t>(bytes.size()));
			offset += padded;
		}
		for (const auto& [name, bytes] : tables) {
			font.append(bytes);
			while (font.size() % 4 != 0) font.zeros(1);
		}
		return font.take();
	}

	// The header of the table stays, what its offsets lead to is wrong.
	std::vector<std::byte> patterned_after_header(const std::vector<std::byte>& font, std::size_t offset, std::size_t length)
	{
		std::vector<std::byte> damaged = font;
		for (std::size_t at = offset + std::min<std::size_t>(length / 2, 32); at < offset + length; ++at) {
			damaged[at] = static_cast<std::byte>((at * 131u) & 0xFFu);
		}
		return damaged;
	}
}

BOOST_AUTO_TEST_CASE(ADamagedTableOfTheFont_NeverGivesIndicesOutsideTheFont)
{
	const std::vector<std::byte> whole = read_font("NotoSans-Regular.ttf");
	std::vector<std::byte> half = whole;
	half.resize(whole.size() / 2);
	build_damaged(half, "a file cut in half");

	// Tables FreeType reads: it refuses the font or reads what is left; either way nothing points outside.
	for (const char* const tag : { "cmap", "hmtx", "loca", "head", "hhea", "maxp" }) {
		const auto [offset, length] = table_of(whole, tag);
		BOOST_REQUIRE_MESSAGE(length > 0u && offset + length <= whole.size(), tag);
		for (const std::byte fill : { std::byte{ 0xFF }, std::byte{ 0x00 }, std::byte{ 0x5A } }) {
			build_damaged(filled(whole, offset, length, fill), std::string(tag) + " filled with " + std::to_string(static_cast<unsigned>(fill)));
		}
		build_damaged(patterned_after_header(whole, offset, length), std::string(tag) + " patterned after its header");
	}
}

BOOST_AUTO_TEST_CASE(ADamagedGposTable_LeavesKerningOut_AndTheRestOfTheFontIsRead)
{
	const std::vector<std::byte> whole = read_font("NotoSans-Regular.ttf");
	const auto [offset, length] = table_of(whole, "GPOS");
	BOOST_REQUIRE(length > 100u && offset + length <= whole.size());

	// The version of the table is wrong: left out whole.
	for (const std::byte fill : { std::byte{ 0xFF }, std::byte{ 0x00 }, std::byte{ 0x5A } }) {
		const auto table = build_damaged(filled(whole, offset, length, fill), "GPOS filled with " + std::to_string(static_cast<unsigned>(fill)));
		BOOST_REQUIRE(table.has_value());
		BOOST_TEST(table->kerning_left_out);
		BOOST_TEST(table->kerning.empty());
		BOOST_TEST(table->glyphs.size() == 3884u);
		BOOST_TEST(table->glyph_of(U'A') != 0u);
	}

	// The kern feature names a lookup that is not in the table; or more lookups than the table has room for.
	const std::size_t feature = first_kern_feature_table(whole, offset);
	BOOST_REQUIRE(feature != 0u && u16_at(whole, feature + 2) > 0u);
	std::vector<std::byte> no_lookup = whole;
	no_lookup[feature + 4] = std::byte{ 0xFF };
	no_lookup[feature + 5] = std::byte{ 0xFF };
	std::vector<std::byte> too_many = whole;
	too_many[feature + 2] = std::byte{ 0xFF };
	too_many[feature + 3] = std::byte{ 0xFF };
	for (const auto* damaged : { &no_lookup, &too_many }) {
		const auto table = build_damaged(*damaged, damaged == &no_lookup ? "a kern lookup that is not there" : "65535 kern lookups");
		BOOST_REQUIRE(table.has_value());
		BOOST_TEST(table->kerning_left_out);
		BOOST_TEST(table->kerning.empty());
		BOOST_TEST(table->glyphs.size() == 3884u);
	}

	const auto sound = fnt::build_font_metrics(whole, 0, default_charset());
	BOOST_REQUIRE(sound);
	BOOST_TEST(!sound->kerning_left_out);
	BOOST_TEST(!sound->kerning.empty());
}

BOOST_AUTO_TEST_CASE(AChainOfCompositeGlyphs40Deep_GivesItsMetricsWithoutLoadingEveryComponent)
{
	const std::vector<rnd::codepoint_range> charset{ { 0x41, 0x41 } };
	// Two levels: the font made here is read, the metrics are those of the headers and of hmtx.
	const auto shallow = fnt::build_font_metrics(composite_chain_font(2), 0, charset);
	BOOST_REQUIRE(shallow.has_value());
	BOOST_TEST(shallow->glyphs.size() == 4u);
	BOOST_TEST(shallow->glyph_of(U'A') == 3u);

	// 40 levels of two references each: 2^40 loads if FreeType loaded every component.
	const auto deep = fnt::build_font_metrics(composite_chain_font(40), 0, charset);
	BOOST_REQUIRE(deep.has_value());
	BOOST_TEST(deep->units_per_em == 1000u);
	BOOST_TEST(deep->ascent == 800);
	BOOST_REQUIRE_EQUAL(deep->glyphs.size(), 42u);
	BOOST_TEST(deep->glyph_of(U'A') == 41u);
	const rnd::glyph_metrics& leaf = deep->glyphs[1];
	BOOST_TEST(leaf.advance == 120u);
	BOOST_TEST(leaf.bearing_x == 0);
	BOOST_TEST(leaf.bearing_y == 100);
	BOOST_TEST(leaf.width == 100u);
	BOOST_TEST(leaf.height == 100u);
	for (const std::uint32_t composite : { 2u, 20u, 41u }) {
		const rnd::glyph_metrics& glyph = deep->glyphs[composite];
		BOOST_TEST(glyph.advance == 120u, composite);
		BOOST_TEST(glyph.bearing_x == 0, composite);
		BOOST_TEST(glyph.bearing_y == 100, composite);
		BOOST_TEST(glyph.width == 110u, composite);
		BOOST_TEST(glyph.height == 100u, composite);
	}
}

BOOST_AUTO_TEST_CASE(ACompositeGlyphOfNotoSans_KeepsTheAdvanceOfItsBase_AndIsTallerThanIt)
{
	const auto table = fnt::build_font_metrics(read_font("NotoSans-Regular.ttf"), 0, default_charset());
	BOOST_REQUIRE(table.has_value());
	const rnd::glyph_metrics* e = table->glyph(table->glyph_of(U'e'));
	const rnd::glyph_metrics* e_acute = table->glyph(table->glyph_of(U'\u00E9'));
	BOOST_REQUIRE(e != nullptr && e_acute != nullptr);
	BOOST_TEST(e_acute->advance == e->advance);
	BOOST_TEST(e_acute->height > e->height);
	BOOST_TEST(e_acute->width > 0u);
}

BOOST_AUTO_TEST_CASE(AFaceIndexAboveTheLowest16Bits_IsRefused)
{
	const std::vector<std::byte> font = read_font("NotoSans-Regular.ttf");
	BOOST_TEST(fnt::build_font_metrics(font, 0, default_charset()).has_value());
	BOOST_TEST(!fnt::build_font_metrics(font, 0x10000, default_charset()).has_value());
	BOOST_TEST(!fnt::build_font_metrics(font, 0x10001, default_charset()).has_value());
}

BOOST_AUTO_TEST_CASE(ACharsetOfMoreThanTheLimit_IsRefusedNotCut)
{
	const std::vector<rnd::codepoint_range> huge{ { 0x0000, 0xFFFF } };
	BOOST_TEST(!fnt::build_font_metrics(read_font("NotoSans-Regular.ttf"), 0, huge).has_value());
}

BOOST_AUTO_TEST_SUITE_END()
