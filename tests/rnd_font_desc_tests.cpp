#include <boost/test/unit_test.hpp>
#include <snk/render/text/rnd_font_chain.h>
#include <snk/render/text/rnd_font_desc.h>
#include <algorithm>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <vector>

// #1652: the charset and the checks of a font.desc, and the walk of a fallback chain. No FreeType here.

namespace
{
	std::vector<rnd::codepoint_range> ranges_of(const std::vector<std::string>& entries)
	{
		std::vector<rnd::codepoint_range> ranges;
		const auto problem = rnd::parse_font_charset(entries, ranges);
		BOOST_REQUIRE_MESSAGE(!problem.has_value(), (problem ? problem->message : std::string()));
		return ranges;
	}

	rnd::font_desc good_desc()
	{
		rnd::font_desc font;
		font.source = res::tag{ "res://fonts/a.ttf" };
		return font;
	}

	std::shared_ptr<const rnd::font_resource> fake_font(const std::string& name, std::vector<std::string> fallback)
	{
		std::vector<res::tag> tags;
		for (const std::string& next : fallback) tags.emplace_back("memory://" + next);
		const res::tag tag{ "memory://" + name };
		return std::make_shared<rnd::font_resource>(tag, std::make_shared<const res::binary_resource>(tag, std::vector<std::byte>{}),
			std::make_shared<const rnd::font_metrics_table>(), std::move(tags), 1.f, 1);
	}

	rnd::font_lookup lookup_of(std::map<std::string, std::shared_ptr<const rnd::font_resource>> fonts)
	{
		return [fonts = std::move(fonts)](const res::tag& tag) -> std::shared_ptr<const rnd::font_resource> {
			const auto it = fonts.find(std::string(tag.view()));
			return it != fonts.end() ? it->second : nullptr;
		};
	}
}

BOOST_AUTO_TEST_SUITE(RndFontDesc)

BOOST_AUTO_TEST_CASE(TheDefaultCharset_IsGood_AndHoldsTheLettersOfEveryLanguageTheGameUses)
{
	rnd::font_desc font = good_desc();
	std::vector<rnd::codepoint_range> ranges;
	BOOST_TEST(!rnd::check_font_desc(font, res::tag{ "res://fonts/a.font.desc" }, ranges).has_value());
	const auto holds = [&ranges](char32_t codepoint) {
		return std::ranges::any_of(ranges, [codepoint](const rnd::codepoint_range& range) { return range.first <= codepoint && codepoint <= range.last; });
	};
	for (const char32_t codepoint : { U'A', U'z', U'0', U'\u00E9', U'\u0416', U'\u0451', U'\u0457', U'\u2019', U'\u2026', U'\u2014', U'\u2116', U'\u00AB', U'\u00BB', U'\u201E', U'\u201C', U'\u00AD', U'\u202F', U'\u2011', U'\u2013', U'\uFFFD' }) {
		BOOST_TEST(holds(codepoint), std::to_string(static_cast<unsigned>(codepoint)));
	}
}

BOOST_AUTO_TEST_CASE(Charset_TakesOneCodepointsAndRanges_InAnyCase_SortedAndMerged)
{
	const auto ranges = ranges_of({ "U+0410-042f", "U+0041", "U+0042-0043", "U+0430-044F", "U+0410" });
	BOOST_REQUIRE_EQUAL(ranges.size(), 2u);
	BOOST_TEST((ranges[0].first == U'A'));
	BOOST_TEST((ranges[0].last == U'C'));
	BOOST_TEST((ranges[1].first == U'\u0410'));
	BOOST_TEST((ranges[1].last == U'\u044F'));
}

BOOST_AUTO_TEST_CASE(Charset_RefusesWhatItDoesNotUnderstand_WithThePathOfTheEntry)
{
	const std::pair<std::vector<std::string>, std::string> bad[] = {
		{ {}, "/charset" },
		{ { "U+0041", "A" }, "/charset/1" },
		{ { "0041" }, "/charset/0" },
		{ { "U+" }, "/charset/0" },
		{ { "U+00G1" }, "/charset/0" },
		{ { "U+0041-" }, "/charset/0" },
		{ { "U+0041-0042-0043" }, "/charset/0" },
		{ { "U+0042-0041" }, "/charset/0" },
		{ { "U+110000" }, "/charset/0" },
		{ { "U+1234567" }, "/charset/0" },
		{ { "U+D800" }, "/charset/0" },
		{ { "U+D000-E000" }, "/charset/0" },
		{ { "U+0020-007E", " U+0041" }, "/charset/1" },
		{ { "u+0041" }, "/charset/0" },
	};
	for (const auto& [entries, path] : bad) {
		std::vector<rnd::codepoint_range> ranges;
		const auto problem = rnd::parse_font_charset(entries, ranges);
		BOOST_REQUIRE_MESSAGE(problem.has_value(), path);
		BOOST_TEST(problem->json_path == path);
		BOOST_TEST(!problem->message.empty());
	}
	// A prefix in lower case is the one thing a person may get wrong that the message must say.
	std::vector<rnd::codepoint_range> ranges;
	const auto problem = rnd::parse_font_charset(std::vector<std::string>{ "u+0041" }, ranges);
	BOOST_REQUIRE(problem);
	BOOST_TEST(problem->message.find("upper case U+") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(Charset_OfMoreCodepointsThanKerningCanAsk_IsRefused)
{
	std::vector<rnd::codepoint_range> ranges;
	BOOST_TEST(!rnd::parse_font_charset(std::vector<std::string>{ "U+0000-07FF" }, ranges).has_value());
	BOOST_TEST(rnd::parse_font_charset(std::vector<std::string>{ "U+0000-0800" }, ranges).has_value());
	// Two ranges that overlap count once.
	BOOST_TEST(!rnd::parse_font_charset(std::vector<std::string>{ "U+0000-07FF", "U+0100-0200" }, ranges).has_value());
}

BOOST_AUTO_TEST_CASE(CheckFontDesc_NamesWhereEachFieldIsWrong)
{
	const res::tag self{ "res://fonts/a.font.desc" };
	std::vector<rnd::codepoint_range> ranges;
	const auto problem_of = [&](const rnd::font_desc& font) {
		const auto problem = rnd::check_font_desc(font, self, ranges);
		return problem ? problem->json_path : std::string("none");
	};
	BOOST_TEST(problem_of(good_desc()) == "none");

	rnd::font_desc font = good_desc();
	font.source = res::tag{};
	BOOST_TEST(problem_of(font) == "/source");
	font = good_desc();
	font.source = res::tag{ "user://fonts/a.ttf" };
	BOOST_TEST(problem_of(font) == "/source");
	font = good_desc();
	font.face_index = -1;
	BOOST_TEST(problem_of(font) == "/face_index");
	for (const float bad : { 0.f, -1.f, std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN() }) {
		font = good_desc();
		font.line_height = bad;
		BOOST_TEST(problem_of(font) == "/line_height");
	}
	for (const int bad : { 65536, 1 << 20 }) {
		font = good_desc();
		font.face_index = bad;
		BOOST_TEST(problem_of(font) == "/face_index");
	}
	font = good_desc();
	font.face_index = 65535;
	BOOST_TEST(problem_of(font) == "none");
	font = good_desc();
	font.line_height = 17.f;
	BOOST_TEST(problem_of(font) == "/line_height");
	font.line_height = 16.f;
	BOOST_TEST(problem_of(font) == "none");
	font = good_desc();
	font.charset = {};
	BOOST_TEST(problem_of(font) == "/charset");
	font = good_desc();
	font.fallback = { res::tag{ "res://fonts/b.font.desc" }, res::tag{} };
	BOOST_TEST(problem_of(font) == "/fallback/1");
}

BOOST_AUTO_TEST_CASE(AFontThatIsItsOwnFallback_IsRefused_InAnyPlaceOfTheList)
{
	const res::tag self{ "res://fonts/a.font.desc" };
	std::vector<rnd::codepoint_range> ranges;
	rnd::font_desc font = good_desc();
	font.fallback = { self };
	auto problem = rnd::check_font_desc(font, self, ranges);
	BOOST_REQUIRE(problem);
	BOOST_TEST(problem->json_path == "/fallback/0");
	font.fallback = { res::tag{ "res://fonts/b.font.desc" }, self };
	problem = rnd::check_font_desc(font, self, ranges);
	BOOST_REQUIRE(problem);
	BOOST_TEST(problem->json_path == "/fallback/1");
}

BOOST_AUTO_TEST_CASE(FontChain_WalksTheFallbacksInOrder_EachFontOnce)
{
	const auto lookup = lookup_of({ { "memory://a", fake_font("a", { "b", "c" }) }, { "memory://b", fake_font("b", { "d" }) },
		{ "memory://c", fake_font("c", { "d" }) }, { "memory://d", fake_font("d", {}) } });
	const rnd::font_chain chain = rnd::walk_font_chain(res::tag{ "memory://a" }, lookup);
	BOOST_TEST(chain.problems.empty());
	std::string order;
	for (const auto& font : chain.fonts) order += std::string(font->get_tag().view()).substr(9);
	BOOST_TEST(order == "abdc");
}

BOOST_AUTO_TEST_CASE(FontChain_StopsAtACycle_AndSaysWhichOne)
{
	const auto lookup = lookup_of({ { "memory://a", fake_font("a", { "b" }) }, { "memory://b", fake_font("b", { "c" }) }, { "memory://c", fake_font("c", { "a" }) } });
	const rnd::font_chain chain = rnd::walk_font_chain(res::tag{ "memory://a" }, lookup);
	BOOST_TEST(chain.fonts.size() == 3u);
	BOOST_REQUIRE_EQUAL(chain.problems.size(), 1u);
	BOOST_TEST(chain.problems[0].find("cycle") != std::string::npos);
	BOOST_TEST(chain.problems[0].find("memory://a -> memory://b -> memory://c -> memory://a") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(FontChain_LeavesOutAFontThatIsNotLoaded_AndAChainThatIsTooLong)
{
	rnd::font_chain chain = rnd::walk_font_chain(res::tag{ "memory://a" }, lookup_of({ { "memory://a", fake_font("a", { "gone", "b" }) }, { "memory://b", fake_font("b", {}) } }));
	BOOST_TEST(chain.fonts.size() == 2u);
	BOOST_REQUIRE_EQUAL(chain.problems.size(), 1u);
	BOOST_TEST(chain.problems[0].find("memory://gone") != std::string::npos);

	std::map<std::string, std::shared_ptr<const rnd::font_resource>> fonts;
	for (int i = 0; i < 12; ++i) {
		const std::string name = "f" + std::to_string(i);
		fonts["memory://" + name] = fake_font(name, i + 1 < 12 ? std::vector<std::string>{ "f" + std::to_string(i + 1) } : std::vector<std::string>{});
	}
	chain = rnd::walk_font_chain(res::tag{ "memory://f0" }, lookup_of(fonts));
	BOOST_TEST(chain.fonts.size() == rnd::k_max_font_chain);
	BOOST_REQUIRE_EQUAL(chain.problems.size(), 1u);
	BOOST_TEST(chain.problems[0].find("longer") != std::string::npos);
}

BOOST_AUTO_TEST_SUITE_END()
