#include <snk/font_rasterizer/fnt_font_metrics.h>

#include <boost/test/unit_test.hpp>

#include <algorithm>
#include <chrono>
#include <future>
#include <memory>
#include <optional>
#include <thread>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// #1652: the metrics table of the shipped Noto Sans, read by FreeType 2.13.3 with the GPOS kerning of snk_ftoption.h.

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

BOOST_AUTO_TEST_CASE(Kerning_IsWhatFreeTypeAnswersForTheGposOfNotoSans)
{
	// The exact values of FreeType 2.13.3 with TT_CONFIG_OPTION_GPOS_KERNING, in font units (1000 per em): GPOS kerning works, v1 has kerning.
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

	// Small on purpose: kerning is asked for every pair of the charset, and each answer from a damaged GPOS or kern table may cost far more than
	// from a sound one; the test is about reading outside the font, not about that cost.
	const std::vector<rnd::codepoint_range>& small_charset()
	{
		static const std::vector<rnd::codepoint_range> ranges{ { 0x41, 0x5A }, { 0x61, 0x7A } };
		return ranges;
	}

	// How many damaged files did not answer in time; the loop of the test stops after a few so the leaked threads stay few.
	int g_unanswered = 0;

	// What a damaged file may give: nothing, or a table whose indices stay inside the font, and soon. A file that is not answered in
	// 15 s fails the test with its name (the thread is left to the end of the process) instead of the whole test run timing out.
	void expect_safe(const std::vector<std::byte>& bytes, const std::string& what)
	{
		using table_result = std::optional<rnd::font_metrics_table>;
		const auto start = std::chrono::steady_clock::now();
		const auto file = std::make_shared<const std::vector<std::byte>>(bytes);
		const auto answer = std::make_shared<std::promise<table_result>>();
		std::future<table_result> pending = answer->get_future();
		std::thread([file, answer] { answer->set_value(fnt::build_font_metrics(*file, 0, small_charset())); }).detach();
		if (pending.wait_for(std::chrono::seconds(15)) != std::future_status::ready) {
			++g_unanswered;
			BOOST_ERROR("a damaged file (" << what << ") was not answered in 15 s");
			return;
		}
		const double milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
		if (milliseconds > 100.0) {
			BOOST_TEST_MESSAGE("a damaged file (" << what << ") took " << milliseconds << " ms");
		}
		const table_result table = pending.get();
		if (!table) return;
		for (const rnd::kerning_pair& pair : table->kerning) {
			BOOST_REQUIRE_MESSAGE(pair.left < table->glyphs.size() && pair.right < table->glyphs.size(), what);
		}
		for (const rnd::cmap_entry& entry : table->cmap) {
			BOOST_REQUIRE_MESSAGE(entry.glyph < table->glyphs.size(), what);
		}
	}
}

BOOST_AUTO_TEST_CASE(ADamagedFileWithAWholeTableDirectory_NeverReadsOutsideTheFont)
{
	const std::vector<std::byte> whole = read_font("NotoSans-Regular.ttf");

	std::vector<std::byte> half = whole;
	half.resize(whole.size() / 2);
	expect_safe(half, "a file cut in half");

	for (const char* const tag : { "GPOS", "kern", "cmap", "hmtx", "loca", "head", "hhea", "maxp" }) {
		if (g_unanswered >= 2) break;
		const auto [offset, length] = table_of(whole, tag);
		if (length == 0) {
			BOOST_REQUIRE_MESSAGE(std::string_view(tag) == "kern", tag);
			continue;
		}
		BOOST_REQUIRE(offset + length <= whole.size());
		for (const std::byte fill : { std::byte{ 0xFF }, std::byte{ 0x00 }, std::byte{ 0x5A } }) {
			std::vector<std::byte> damaged = whole;
			std::fill(damaged.begin() + static_cast<std::ptrdiff_t>(offset), damaged.begin() + static_cast<std::ptrdiff_t>(offset + length), fill);
			expect_safe(damaged, std::string(tag) + " filled with " + std::to_string(static_cast<unsigned>(fill)));
		}
		// Only the middle of the table: the header stays, the lookups behind it are wrong.
		std::vector<std::byte> middle = whole;
		for (std::size_t at = offset + std::min<std::size_t>(length / 2, 32); at < offset + length; ++at) {
			middle[at] = static_cast<std::byte>((at * 131u) & 0xFFu);
		}
		expect_safe(middle, std::string(tag) + " patterned after its header");
	}
	BOOST_TEST(table_of(whole, "GPOS").second > 0u);
}

BOOST_AUTO_TEST_CASE(ACharsetOfMoreThanTheLimit_IsRefusedNotCut)
{
	const std::vector<rnd::codepoint_range> huge{ { 0x0000, 0xFFFF } };
	BOOST_TEST(!fnt::build_font_metrics(read_font("NotoSans-Regular.ttf"), 0, huge).has_value());
}

BOOST_AUTO_TEST_SUITE_END()
