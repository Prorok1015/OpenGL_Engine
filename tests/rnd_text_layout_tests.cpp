#include <boost/test/unit_test.hpp>
#include <snk/model_codec/res_tag.h>
#include <snk/render/text/rnd_text_layout.h>
#include <snk/render/text/rnd_text_shaper.h>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <memory_resource>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// layout_text (US-68-E #1654, EPIC-68 section 4.4) over a stub shaper: glyph index = codepoint, advances from a table,
// no font file and no FreeType. The layout sees nothing but the shaper, so these are the whole of its rules.

namespace {

constexpr float k_ascent = 0.8f;
constexpr float k_descent = 0.2f;
constexpr float k_letter = 0.5f;
constexpr float k_space = 0.25f;
constexpr float k_bearing_y = 0.7f;

struct decoded_cp
{
	char32_t cp = 0;
	std::uint32_t byte = 0;
};

// Valid UTF-8 only: the layout hands the shaper what it decoded and encoded again.
std::vector<decoded_cp> decode(std::string_view text)
{
	std::vector<decoded_cp> out;
	for (std::size_t at = 0; at < text.size();) {
		const auto lead = static_cast<std::uint8_t>(text[at]);
		const std::size_t length = lead < 0x80 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
		char32_t cp = length == 1 ? lead : length == 2 ? (lead & 0x1Fu) : length == 3 ? (lead & 0x0Fu) : (lead & 0x07u);
		for (std::size_t k = 1; k < length; ++k) {
			cp = (cp << 6) | (static_cast<std::uint8_t>(text[at + k]) & 0x3Fu);
		}
		out.push_back(decoded_cp{ cp, static_cast<std::uint32_t>(at) });
		at += length;
	}
	return out;
}

bool is_mark(char32_t cp)
{
	return cp >= 0x0300 && cp <= 0x036F;
}

class stub_shaper : public rnd::text_shaper_interface
{
public:
	rnd::shape_status shape(std::string_view utf8, const rnd::shape_params&,
		std::pmr::vector<rnd::shaped_glyph>& out) const override
	{
		if (!ready || pending.contains(std::string{ utf8 })) {
			return rnd::shape_status::not_ready;
		}
		std::u32string call;
		const std::size_t first = out.size();
		char32_t previous = 0;
		for (const decoded_cp& each : decode(utf8)) {
			call.push_back(each.cp);
			rnd::shaped_glyph glyph;
			glyph.glyph_index = missing.contains(each.cp) ? 0u : static_cast<std::uint32_t>(each.cp);
			glyph.font_index = static_cast<std::uint16_t>(fallback.contains(each.cp) ? 1 : 0);
			glyph.advance = advance(each.cp);
			glyph.cluster = each.byte;
			if (is_mark(each.cp) && !split_marks && out.size() > first) {
				glyph.cluster = out.back().cluster;
			}
			if (const auto kern = kerning.find({ previous, each.cp }); kern != kerning.end() && out.size() > first) {
				out.back().advance += kern->second;
				glyph.unsafe_to_break = true;
			}
			out.push_back(glyph);
			previous = each.cp;
		}
		calls.push_back(std::move(call));
		return rnd::shape_status::ok;
	}

	rnd::shape_status line_metrics(const rnd::shape_params&, rnd::font_line_metrics& out) const override
	{
		if (!ready) {
			return rnd::shape_status::not_ready;
		}
		out = metrics;
		return rnd::shape_status::ok;
	}

	rnd::glyph_box box(const rnd::shape_params&, std::uint16_t, std::uint32_t glyph_index) const override
	{
		const auto cp = static_cast<char32_t>(glyph_index);
		if (cp == U' ' || cp == U' ' || cp == U' ' || no_box.contains(cp)) {
			return {};
		}
		return rnd::glyph_box{ glm::vec2{ 0.0f, k_bearing_y }, glm::vec2{ 0.4f, 0.7f } };
	}

	float advance(char32_t cp) const
	{
		if (is_mark(cp)) {
			return 0.0f;
		}
		return cp == U' ' || cp == U' ' || cp == U' ' ? k_space : k_letter;
	}

	bool ready = true;
	rnd::font_line_metrics metrics{ k_ascent, k_descent, 0.0f };
	// Strings this shaper is not ready for: a fallback font of the hyphen or the ellipsis still loading.
	std::set<std::string> pending;
	bool split_marks = false;
	std::set<char32_t> fallback;
	std::set<char32_t> missing;
	std::set<char32_t> no_box;
	std::map<std::pair<char32_t, char32_t>, float> kerning;
	mutable std::vector<std::u32string> calls;
};

const res::tag k_fonts[] = { res::tag{ "res://fonts/main.font.desc" }, res::tag{ "res://fonts/fallback.font.desc" } };

struct layout_fixture
{
	rnd::text_layout_params params(std::string_view text, float width = 0.0f) const
	{
		rnd::text_layout_params result;
		result.text = text;
		result.font_chain = k_fonts;
		result.size = 1.0f;
		result.box = glm::vec2{ width, 0.0f };
		return result;
	}

	rnd::glyph_run lay_out(const rnd::text_layout_params& with) const
	{
		return rnd::layout_text(with, shaper, std::pmr::new_delete_resource());
	}

	// The drawn glyphs of a line (spaces draw nothing) as codepoints.
	static std::u32string line_text(const rnd::glyph_run& run, std::uint32_t line)
	{
		std::u32string text;
		for (const rnd::glyph_quad& quad : run.quads) {
			if (quad.line == line) {
				text.push_back(static_cast<char32_t>(quad.glyph_index));
			}
		}
		return text;
	}

	static bool same(float a, float b)
	{
		return std::fabs(a - b) < 1e-4f;
	}

	stub_shaper shaper;
};

}

BOOST_FIXTURE_TEST_SUITE(RndTextLayoutTests, layout_fixture)

BOOST_AUTO_TEST_CASE(LatinPangram_OneLine_EveryLetterInOrder_TheWidthIsTheAdvances)
{
	const std::string_view text = "The quick brown fox jumps over the lazy dog";
	auto with = params(text);
	with.size = 10.0f;
	const rnd::glyph_run run = lay_out(with);
	BOOST_TEST(static_cast<int>(run.status) == static_cast<int>(rnd::layout_status::ok));
	BOOST_TEST(run.lines == 1u);
	std::u32string letters;
	for (const decoded_cp& each : decode(text)) {
		if (each.cp != U' ') {
			letters.push_back(each.cp);
		}
	}
	BOOST_TEST((line_text(run, 0) == letters));
	BOOST_TEST(same(run.bounds.x, (35 * k_letter + 8 * k_space) * 10.0f));
	BOOST_TEST(same(run.bounds.y, (k_ascent + k_descent) * 10.0f));
	for (std::size_t i = 1; i < run.quads.size(); ++i) {
		BOOST_TEST(run.quads[i].position.x > run.quads[i - 1].position.x);
	}
}

BOOST_AUTO_TEST_CASE(CyrillicPangram_EveryLetterInOrder_ClustersAreSourceBytes)
{
	const std::string_view text = "Съешь же ещё этих мягких французских булок, да выпей чаю";
	const rnd::glyph_run run = lay_out(params(text));
	BOOST_TEST(run.lines == 1u);
	std::vector<decoded_cp> letters;
	for (const decoded_cp& each : decode(text)) {
		if (each.cp != U' ') {
			letters.push_back(each);
		}
	}
	BOOST_REQUIRE(run.quads.size() == letters.size());
	for (std::size_t i = 0; i < letters.size(); ++i) {
		BOOST_TEST(run.quads[i].glyph_index == static_cast<std::uint32_t>(letters[i].cp));
		BOOST_TEST(run.quads[i].cluster == letters[i].byte);
	}
}

BOOST_AUTO_TEST_CASE(WordWrap_BreaksAtSpaces_TrailingSpacesDoNotCount)
{
	const rnd::glyph_run run = lay_out(params("aaa bbb ccc", 3.6f));
	BOOST_TEST(run.lines == 2u);
	BOOST_TEST((line_text(run, 0) == U"aaabbb"));
	BOOST_TEST((line_text(run, 1) == U"ccc"));
	BOOST_TEST(same(run.bounds.x, 6 * k_letter + k_space));
	BOOST_TEST(same(run.bounds.y, k_ascent + k_descent + (k_ascent + k_descent)));
}

BOOST_AUTO_TEST_CASE(WordWrap_BreaksAfterAHyphenAndADash)
{
	const rnd::glyph_run hyphen = lay_out(params("aa-bb", 1.6f));
	BOOST_TEST(hyphen.lines == 2u);
	BOOST_TEST((line_text(hyphen, 0) == U"aa-"));
	BOOST_TEST((line_text(hyphen, 1) == U"bb"));
	const rnd::glyph_run dash = lay_out(params("aa\xE2\x80\x94" "bb", 1.6f));
	BOOST_TEST((line_text(dash, 0) == U"aa—"));
	BOOST_TEST((line_text(dash, 1) == U"bb"));
}

BOOST_AUTO_TEST_CASE(CharacterWrap_BreaksInsideWords)
{
	auto with = params("abcdef", 1.6f);
	with.wrap = rnd::text_wrap::character;
	const rnd::glyph_run run = lay_out(with);
	BOOST_TEST(run.lines == 2u);
	BOOST_TEST((line_text(run, 0) == U"abc"));
	BOOST_TEST((line_text(run, 1) == U"def"));
}

BOOST_AUTO_TEST_CASE(WordWrap_AWordLongerThanTheLine_IsCutByCharacters)
{
	const rnd::glyph_run run = lay_out(params("ab abcdefgh", 1.6f));
	BOOST_TEST(run.lines == 4u);
	BOOST_TEST((line_text(run, 0) == U"ab"));
	BOOST_TEST((line_text(run, 1) == U"abc"));
	BOOST_TEST((line_text(run, 2) == U"def"));
	BOOST_TEST((line_text(run, 3) == U"gh"));
}

BOOST_AUTO_TEST_CASE(NoWrap_AWideLineStaysOneLine)
{
	auto with = params("aaa bbb ccc", 2.0f);
	with.wrap = rnd::text_wrap::none;
	const rnd::glyph_run run = lay_out(with);
	BOOST_TEST(run.lines == 1u);
	BOOST_TEST(!run.truncated);
}

BOOST_AUTO_TEST_CASE(Newlines_StartLines_CarriageReturnsAndControlsAreDropped)
{
	const rnd::glyph_run run = lay_out(params("a\r\nb\x07" "c\n\nd"));
	BOOST_TEST(run.lines == 4u);
	BOOST_TEST((line_text(run, 0) == U"a"));
	BOOST_TEST((line_text(run, 1) == U"bc"));
	BOOST_TEST((line_text(run, 2) == U""));
	BOOST_TEST((line_text(run, 3) == U"d"));
	BOOST_REQUIRE(run.quads.size() == 4u);
	BOOST_TEST(run.quads[2].cluster == 5u);	// 'c' after the dropped BEL
	BOOST_TEST(same(run.quads[3].position.y - run.quads[0].position.y, 3 * (k_ascent + k_descent)));
}

BOOST_AUTO_TEST_CASE(Tab_GoesToTheNextStopOfFourSpaces)
{
	const rnd::glyph_run leading = lay_out(params("\tb"));
	BOOST_REQUIRE(leading.quads.size() == 1u);
	BOOST_TEST(same(leading.quads[0].position.x, 4 * k_space));
	const rnd::glyph_run after = lay_out(params("a\tb"));
	BOOST_REQUIRE(after.quads.size() == 2u);
	BOOST_TEST(same(after.quads[1].position.x, 4 * k_space));
	const rnd::glyph_run past = lay_out(params("aaa\tb"));
	BOOST_REQUIRE(past.quads.size() == 4u);
	BOOST_TEST(same(past.quads[3].position.x, 8 * k_space));
}

BOOST_AUTO_TEST_CASE(NoBreakSpaceAndHyphen_KeepTheirNeighboursOnOneLine)
{
	for (const std::string_view joiner : { std::string_view{ "\xC2\xA0" }, std::string_view{ "\xE2\x80\xAF" },
			 std::string_view{ "\xE2\x80\x91" } }) {
		const std::string text = "aa bb" + std::string{ joiner } + "cc";
		const rnd::glyph_run run = lay_out(params(text, 3.0f));
		BOOST_TEST(run.lines == 2u);
		BOOST_TEST((line_text(run, 0) == U"aa"));
		const std::u32string second = line_text(run, 1);
		BOOST_TEST((second.front() == U'b' && second.back() == U'c'));
	}
}

BOOST_AUTO_TEST_CASE(SoftHyphen_AtABreak_DrawsAHyphen)
{
	const rnd::glyph_run run = lay_out(params("abc\xC2\xAD" "def", 2.2f));
	BOOST_TEST(run.lines == 2u);
	BOOST_TEST((line_text(run, 0) == U"abc-"));
	BOOST_TEST((line_text(run, 1) == U"def"));
	BOOST_REQUIRE(run.quads.size() == 7u);
	BOOST_TEST(run.quads[3].cluster == 3u);	// the hyphen is the soft hyphen's
	BOOST_TEST(run.quads[4].cluster == 5u);
}

BOOST_AUTO_TEST_CASE(SoftHyphen_WithoutABreak_DrawsNothingAndTakesNoWidth)
{
	const rnd::glyph_run run = lay_out(params("abc\xC2\xAD" "def"));
	BOOST_TEST(run.lines == 1u);
	BOOST_TEST((line_text(run, 0) == U"abcdef"));
	BOOST_TEST(same(run.bounds.x, 6 * k_letter));
}

BOOST_AUTO_TEST_CASE(EllipsisByWidth_CutsWholeClusters_DropsTheSpacesBeforeIt)
{
	auto with = params("abcd efgh", 2.0f);
	with.wrap = rnd::text_wrap::none;
	with.overflow = rnd::text_overflow::ellipsis;
	const rnd::glyph_run run = lay_out(with);
	BOOST_TEST(run.truncated);
	BOOST_TEST((line_text(run, 0) == U"abc…"));
	BOOST_TEST(run.bounds.x <= 2.0f + 1e-4f);

	auto spaced = params("ab cdef", 1.6f);
	spaced.wrap = rnd::text_wrap::none;
	spaced.overflow = rnd::text_overflow::ellipsis;
	const rnd::glyph_run cut = lay_out(spaced);
	BOOST_TEST((line_text(cut, 0) == U"ab…"));
	BOOST_REQUIRE(cut.quads.size() == 3u);
	BOOST_TEST(same(cut.quads[2].position.x, 2 * k_letter));	// right after "ab", not after the space
}

BOOST_AUTO_TEST_CASE(EllipsisByLines_EndsTheLastKeptLine)
{
	auto with = params("aaa bbb ccc ddd eee", 3.6f);
	with.max_lines = 2;
	with.overflow = rnd::text_overflow::ellipsis;
	const rnd::glyph_run run = lay_out(with);
	BOOST_TEST(run.lines == 2u);
	BOOST_TEST(run.truncated);
	BOOST_TEST((line_text(run, 0) == U"aaabbb"));
	BOOST_TEST((line_text(run, 1) == U"cccdd…"));
}

BOOST_AUTO_TEST_CASE(EllipsisByBoxHeight_KeepsTheLinesThatFit)
{
	auto with = params("aaa bbb ccc", 1.6f);
	with.box.y = 1.5f;	// one line: ascent + descent = 1, the next needs 1 more
	with.overflow = rnd::text_overflow::ellipsis;
	const rnd::glyph_run run = lay_out(with);
	BOOST_TEST(run.lines == 1u);
	BOOST_TEST((line_text(run, 0) == U"aa…"));
}

BOOST_AUTO_TEST_CASE(Ellipsis_MissingFromTheFont_IsThreeDots)
{
	shaper.missing.insert(U'…');
	auto with = params("abcdefgh", 2.6f);
	with.wrap = rnd::text_wrap::none;
	with.overflow = rnd::text_overflow::ellipsis;
	const rnd::glyph_run run = lay_out(with);
	BOOST_TEST((line_text(run, 0) == U"ab..."));
}

BOOST_AUTO_TEST_CASE(ClipAndVisible_AtTheLineLimit)
{
	auto clip = params("aaa bbb ccc", 1.6f);
	clip.max_lines = 1;
	clip.overflow = rnd::text_overflow::clip;
	const rnd::glyph_run clipped = lay_out(clip);
	BOOST_TEST(clipped.lines == 1u);
	BOOST_TEST(clipped.truncated);
	BOOST_TEST((line_text(clipped, 0) == U"aaa"));

	auto visible = clip;
	visible.overflow = rnd::text_overflow::visible;
	const rnd::glyph_run all = lay_out(visible);
	BOOST_TEST(all.lines == 3u);
	BOOST_TEST(!all.truncated);
}

BOOST_AUTO_TEST_CASE(InvalidUtf8_OneReplacementPerSequence)
{
	const rnd::glyph_run incomplete = lay_out(params("a\xE2\x82" "b"));
	BOOST_TEST((line_text(incomplete, 0) == U"a�b"));
	BOOST_REQUIRE(incomplete.quads.size() == 3u);
	BOOST_TEST(incomplete.quads[1].cluster == 1u);
	BOOST_TEST(incomplete.quads[2].cluster == 3u);
	const rnd::glyph_run stray = lay_out(params("\xFF\xFE"));
	BOOST_TEST((line_text(stray, 0) == U"��"));
	const rnd::glyph_run overlong = lay_out(params("\xC0\xAF" "x"));
	BOOST_TEST((line_text(overlong, 0) == U"��x"));
}

BOOST_AUTO_TEST_CASE(CombiningMark_StaysWithItsBase_EvenWhenTheShaperSplitsIt)
{
	for (const bool split : { false, true }) {
		shaper.split_marks = split;
		auto with = params("ae\xCC\x81", 0.6f);
		with.wrap = rnd::text_wrap::character;
		const rnd::glyph_run run = lay_out(with);
		BOOST_TEST(run.lines == 2u);
		BOOST_TEST((line_text(run, 0) == U"a"));
		BOOST_TEST((line_text(run, 1) == U"é"));
	}
}

BOOST_AUTO_TEST_CASE(Alignment_InsideTheBox)
{
	auto with = params("ab", 2.0f);
	with.box.y = 3.0f;
	with.align_h = rnd::text_align_h::center;
	with.align_v = rnd::text_align_v::middle;
	const rnd::glyph_run centered = lay_out(with);
	BOOST_REQUIRE(!centered.quads.empty());
	BOOST_TEST(same(centered.quads[0].position.x, 0.5f));
	BOOST_TEST(same(centered.quads[0].position.y, 1.0f + k_ascent - k_bearing_y));

	with.align_h = rnd::text_align_h::right;
	with.align_v = rnd::text_align_v::bottom;
	const rnd::glyph_run right = lay_out(with);
	BOOST_TEST(same(right.quads[0].position.x, 1.0f));
	BOOST_TEST(same(right.quads[0].position.y, 2.0f + k_ascent - k_bearing_y));
}

BOOST_AUTO_TEST_CASE(FontNotLoaded_NothingIsLaidOut)
{
	shaper.ready = false;
	const rnd::glyph_run run = lay_out(params("abc"));
	BOOST_TEST(static_cast<int>(run.status) == static_cast<int>(rnd::layout_status::not_ready));
	BOOST_TEST(run.quads.empty());
	BOOST_TEST(run.lines == 0u);
}

BOOST_AUTO_TEST_CASE(AGlyphWithoutABox_MovesNothingElse)
{
	const rnd::glyph_run full = lay_out(params("abc"));
	shaper.no_box.insert(U'b');
	const rnd::glyph_run gap = lay_out(params("abc"));
	BOOST_REQUIRE(full.quads.size() == 3u);
	BOOST_REQUIRE(gap.quads.size() == 2u);
	BOOST_TEST(same(gap.quads[0].position.x, full.quads[0].position.x));
	BOOST_TEST(same(gap.quads[1].position.x, full.quads[2].position.x));
	BOOST_TEST(same(gap.bounds.x, full.bounds.x));
}

BOOST_AUTO_TEST_CASE(FallbackFont_IndexComesFromTheShaper)
{
	shaper.fallback.insert(U'x');
	const rnd::glyph_run run = lay_out(params("axb"));
	BOOST_REQUIRE(run.quads.size() == 3u);
	BOOST_TEST(run.quads[0].font_index == 0u);
	BOOST_TEST(run.quads[1].font_index == 1u);
	BOOST_TEST(run.quads[2].font_index == 0u);
}

BOOST_AUTO_TEST_CASE(BreakAtAnUnsafeGlyph_ShapesBothPartsAgain)
{
	shaper.kerning[{ U'A', U'V' }] = -0.1f;
	auto with = params("AV", 0.6f);
	with.wrap = rnd::text_wrap::character;
	const rnd::glyph_run run = lay_out(with);
	BOOST_TEST(run.lines == 2u);
	BOOST_TEST((line_text(run, 0) == U"A"));
	BOOST_TEST((line_text(run, 1) == U"V"));
	BOOST_TEST(same(run.bounds.x, k_letter));	// A without the kerning it had before V
	bool alone = false;
	for (const std::u32string& call : shaper.calls) {
		alone = alone || call == U"A";
	}
	BOOST_TEST(alone);
}

BOOST_AUTO_TEST_CASE(SizeNotPositive_OrNotFinite_IsAnEmptyRun)
{
	for (const float size : { 0.0f, -1.0f, std::numeric_limits<float>::quiet_NaN(),
			 std::numeric_limits<float>::infinity() }) {
		auto with = params("abc");
		with.size = size;
		const rnd::glyph_run run = lay_out(with);
		BOOST_TEST(static_cast<int>(run.status) == static_cast<int>(rnd::layout_status::ok));
		BOOST_TEST(run.lines == 0u);
		BOOST_TEST(run.quads.empty());
	}
}

BOOST_AUTO_TEST_CASE(BoxNotPositive_OrNotFinite_IsNoLimit)
{
	constexpr float infinite = std::numeric_limits<float>::infinity();
	constexpr float not_a_number = std::numeric_limits<float>::quiet_NaN();
	for (const float width : { -5.0f, infinite, not_a_number }) {
		const rnd::glyph_run run = lay_out(params("aaa bbb ccc", width));
		BOOST_TEST(run.lines == 1u);
		BOOST_TEST(!run.truncated);
	}
	for (const float height : { 1e30f, infinite, not_a_number }) {
		auto with = params("a\nb\nc");
		with.box.y = height;
		with.overflow = rnd::text_overflow::ellipsis;
		with.align_v = rnd::text_align_v::middle;
		const rnd::glyph_run run = lay_out(with);
		BOOST_TEST(run.lines == 3u);
		BOOST_TEST(!run.truncated);
		for (const rnd::glyph_quad& quad : run.quads) {
			BOOST_TEST(std::isfinite(quad.position.y));
		}
	}
}

BOOST_AUTO_TEST_CASE(TrailingNewline_IsAnEmptyLine_DroppingItTruncatesNothing)
{
	BOOST_TEST(lay_out(params("a\n")).lines == 2u);
	auto with = params("a\n");
	with.max_lines = 1;
	with.overflow = rnd::text_overflow::ellipsis;
	const rnd::glyph_run run = lay_out(with);
	BOOST_TEST(run.lines == 1u);
	BOOST_TEST(!run.truncated);
	BOOST_TEST((line_text(run, 0) == U"a"));
}

BOOST_AUTO_TEST_CASE(EllipsisCluster_IsTheFirstCharacterItStandsFor)
{
	auto lines = params("a\n\nb");
	lines.max_lines = 2;
	lines.overflow = rnd::text_overflow::ellipsis;
	const rnd::glyph_run dropped = lay_out(lines);
	BOOST_TEST(dropped.lines == 2u);
	BOOST_TEST(dropped.truncated);
	BOOST_TEST((line_text(dropped, 1) == U"\u2026"));
	BOOST_REQUIRE(dropped.quads.size() == 2u);
	BOOST_TEST(dropped.quads[1].cluster == 3u);	// 'b'

	auto width = params("abcd efgh", 2.0f);
	width.wrap = rnd::text_wrap::none;
	width.overflow = rnd::text_overflow::ellipsis;
	const rnd::glyph_run cut = lay_out(width);
	BOOST_REQUIRE(cut.quads.size() == 4u);
	BOOST_TEST(cut.quads[3].cluster == 3u);	// 'd', the first character cut
}

BOOST_AUTO_TEST_CASE(ReshapedLine_WiderThanTheBox_BreaksEarlier_TheRestKeepsItsKerning)
{
	shaper.kerning[{ U'A', U'V' }] = -0.1f;
	auto with = params("XAV", 0.95f);
	with.wrap = rnd::text_wrap::character;
	const rnd::glyph_run run = lay_out(with);
	BOOST_TEST(run.lines == 2u);
	BOOST_TEST((line_text(run, 0) == U"X"));
	BOOST_TEST((line_text(run, 1) == U"AV"));
	BOOST_TEST(run.bounds.x <= 0.95f + 1e-4f);
}

BOOST_AUTO_TEST_CASE(HyphenOrEllipsisNotReady_TheRunIsNotReady)
{
	shaper.pending.insert("-");
	const rnd::glyph_run hyphen = lay_out(params("abc\xC2\xAD" "def", 2.2f));
	BOOST_TEST(static_cast<int>(hyphen.status) == static_cast<int>(rnd::layout_status::not_ready));
	shaper.pending = { "\xE2\x80\xA6" };
	auto with = params("abcdefgh", 1.6f);
	with.wrap = rnd::text_wrap::none;
	with.overflow = rnd::text_overflow::ellipsis;
	const rnd::glyph_run ellipsis = lay_out(with);
	BOOST_TEST(static_cast<int>(ellipsis.status) == static_cast<int>(rnd::layout_status::not_ready));
}

BOOST_AUTO_TEST_CASE(InvalidUtf8_MaximalSubparts)
{
	BOOST_TEST((line_text(lay_out(params("a\xE2\x82")), 0) == U"a\uFFFD"));			// cut off at the end
	BOOST_TEST((line_text(lay_out(params("\xED\xA0\x80")), 0) == U"\uFFFD\uFFFD\uFFFD"));	// a surrogate
	BOOST_TEST((line_text(lay_out(params("\xF4\x90\x80\x80")), 0) == U"\uFFFD\uFFFD\uFFFD\uFFFD"));	// > U+10FFFF
	BOOST_TEST((line_text(lay_out(params("\xE0\x80\x80")), 0) == U"\uFFFD\uFFFD\uFFFD"));	// overlong
	const rnd::glyph_run emoji = lay_out(params("a\xF0\x9F\x98\x80" "b"));
	BOOST_TEST((line_text(emoji, 0) == U"a\U0001F600b"));
	BOOST_REQUIRE(emoji.quads.size() == 3u);
	BOOST_TEST(emoji.quads[1].cluster == 1u);
	BOOST_TEST(emoji.quads[2].cluster == 5u);
}

BOOST_AUTO_TEST_CASE(LineSpacing_ScalesTheStepBetweenLines)
{
	auto with = params("a\nb");
	with.line_spacing = 1.5f;
	const rnd::glyph_run run = lay_out(with);
	BOOST_REQUIRE(run.quads.size() == 2u);
	BOOST_TEST(same(run.quads[1].position.y - run.quads[0].position.y, 1.5f * (k_ascent + k_descent)));
	BOOST_TEST(same(run.bounds.y, 1.5f * (k_ascent + k_descent) + k_ascent + k_descent));
}

BOOST_AUTO_TEST_CASE(Tab_IsABreakLikeASpace_AndHangs)
{
	const rnd::glyph_run run = lay_out(params("aa\tbb", 1.6f));
	BOOST_TEST(run.lines == 2u);
	BOOST_TEST((line_text(run, 0) == U"aa"));
	BOOST_TEST((line_text(run, 1) == U"bb"));
	BOOST_REQUIRE(run.quads.size() == 4u);
	BOOST_TEST(same(run.quads[2].position.x, 0.0f));
	BOOST_TEST(same(run.bounds.x, 1.0f));
}

BOOST_AUTO_TEST_CASE(Ellipsis_OnALineEndingInASoftHyphenBreak_ReplacesTheHyphen)
{
	auto with = params("abc\xC2\xAD" "def ghi", 2.2f);
	with.max_lines = 1;
	with.overflow = rnd::text_overflow::ellipsis;
	const rnd::glyph_run run = lay_out(with);
	BOOST_TEST(run.lines == 1u);
	BOOST_TEST((line_text(run, 0) == U"abc\u2026"));
	BOOST_REQUIRE(run.quads.size() == 4u);
	BOOST_TEST(run.quads[3].cluster == 5u);	// 'd'
}

BOOST_AUTO_TEST_CASE(SoftHyphen_InCharacterWrap_DrawsNoHyphen)
{
	auto with = params("abc\xC2\xAD" "def", 2.2f);
	with.wrap = rnd::text_wrap::character;
	const rnd::glyph_run run = lay_out(with);
	BOOST_TEST(run.lines == 2u);
	BOOST_TEST((line_text(run, 0) == U"abcd"));
	BOOST_TEST((line_text(run, 1) == U"ef"));
}

BOOST_AUTO_TEST_CASE(AWideLine_StickOutOfTheBoxByItsAlignment)
{
	auto with = params("abcd", 1.0f);
	with.wrap = rnd::text_wrap::none;
	with.align_h = rnd::text_align_h::center;
	BOOST_TEST(same(lay_out(with).quads[0].position.x, -0.5f));
	with.align_h = rnd::text_align_h::right;
	BOOST_TEST(same(lay_out(with).quads[0].position.x, -1.0f));
}

// #1658: what the editor says of a text comes from its layout.
BOOST_AUTO_TEST_CASE(ATextLargerThanItsBox_SticksOut_OnlyWhenItsOverflowIsVisible)
{
	auto with = params("abcd", 1.0f);
	with.wrap = rnd::text_wrap::none;
	BOOST_TEST(lay_out(with).sticks_out);
	with.overflow = rnd::text_overflow::clip;
	BOOST_TEST(!lay_out(with).sticks_out);
	with.overflow = rnd::text_overflow::ellipsis;
	BOOST_TEST(!lay_out(with).sticks_out);

	auto high = params("aaa bbb", 1.6f);
	high.box.y = 1.5f;
	BOOST_TEST(lay_out(high).lines == 2u);
	BOOST_TEST(lay_out(high).sticks_out);
	high.box.y = 2.0f;
	BOOST_TEST(!lay_out(high).sticks_out);
	BOOST_TEST(!lay_out(params("abcd")).sticks_out);
}

// The line of a real font is higher than its em (Noto Sans: 1.36), a button is often not.
BOOST_AUTO_TEST_CASE(ABoxLowerThanTheLine_IsFine_WhileTheLettersAreInside)
{
	shaper.metrics = rnd::font_line_metrics{ 1.07f, 0.29f, 0.0f };
	auto with = params("abcd");
	with.box.y = 1.0f;
	with.align_v = rnd::text_align_v::middle;
	BOOST_TEST(lay_out(with).bounds.y > with.box.y);
	BOOST_TEST(!lay_out(with).sticks_out);
	with.align_v = rnd::text_align_v::bottom;
	BOOST_TEST(!lay_out(with).sticks_out);
	// The baseline is below the box.
	with.align_v = rnd::text_align_v::top;
	BOOST_TEST(lay_out(with).sticks_out);

	with.text = "abcd\nabcd";
	for (const rnd::text_align_v align : { rnd::text_align_v::top, rnd::text_align_v::middle, rnd::text_align_v::bottom }) {
		with.align_v = align;
		BOOST_TEST_CONTEXT("alignment " << static_cast<int>(align)) {
			BOOST_TEST(lay_out(with).sticks_out);
		}
	}
	// The second line has no letters.
	with.text = "abcd\n";
	with.box.y = 1.5f;
	with.align_v = rnd::text_align_v::top;
	BOOST_TEST(!lay_out(with).sticks_out);
}

BOOST_AUTO_TEST_CASE(ATextInABoxOfItsMeasuredSize_Fits)
{
	for (const float size : { 0.013f, 0.1f, 1.0f, 7.3f, 33.3f, 1000.0f }) {
		for (const std::string_view text : { std::string_view{ "a" }, std::string_view{ "The quick brown fox jumps over the lazy dog" },
				std::string_view{ "one\ntwo three\nfour" } }) {
			auto with = params(text);
			with.size = size;
			const rnd::glyph_run measured = lay_out(with);
			with.box = measured.bounds;
			const rnd::glyph_run placed = lay_out(with);
			BOOST_TEST_CONTEXT(text << " at " << size) {
				BOOST_TEST(placed.lines == measured.lines);
				BOOST_TEST(!placed.sticks_out);
			}
		}
	}
}

BOOST_AUTO_TEST_CASE(CharactersWithoutAGlyph_AreCounted_WithTheFirstDifferentOnes)
{
	BOOST_TEST(lay_out(params("ab cd")).missing_glyphs == 0u);
	shaper.missing = { U'x', U'y', U' ' };
	const rnd::glyph_run run = lay_out(params("xa y\tx\nx"));
	BOOST_TEST(run.missing_glyphs == 4u);
	BOOST_TEST((run.missing_examples == std::array<char32_t, 4>{ U'x', U'y', 0, 0 }));

	shaper.missing = { U'a', U'b', U'c', U'd', U'e' };
	const rnd::glyph_run many = lay_out(params("abcde", 1.1f));
	BOOST_TEST(many.missing_glyphs == 5u);
	BOOST_TEST((many.missing_examples == std::array<char32_t, 4>{ U'a', U'b', U'c', U'd' }));
}

BOOST_AUTO_TEST_CASE(EmptyText_NoLines)
{
	const rnd::glyph_run run = lay_out(params(""));
	BOOST_TEST(static_cast<int>(run.status) == static_cast<int>(rnd::layout_status::ok));
	BOOST_TEST(run.lines == 0u);
	BOOST_TEST(run.quads.empty());
}

BOOST_AUTO_TEST_SUITE_END()
