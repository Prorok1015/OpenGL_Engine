#include <boost/test/unit_test.hpp>
#include "edt_font_problems.h"
#include <snk/editor/edt_problem_list.h>
#include <snk/render/text/rnd_font_resource.h>
#include <algorithm>
#include <format>
#include <map>
#include <string>
#include <vector>

// #1652: the rows of the Problems source `fonts`: a font.desc that did not load, a cut fallback chain, a font without its kerning; and when the
// publisher asks again. No resource system: the loads are what a port says.

namespace
{
	res::tag tag_of(const std::string& name)
	{
		return res::tag{ "res://fonts/" + name + ".font.desc" };
	}

	std::shared_ptr<const rnd::font_resource> make_font(const res::tag& tag, std::vector<res::tag> fallback = {}, bool kerning_left_out = false)
	{
		auto metrics = std::make_shared<rnd::font_metrics_table>();
		metrics->kerning_left_out = kerning_left_out;
		return std::make_shared<rnd::font_resource>(tag, nullptr, metrics, std::move(fallback), 1.f, 1);
	}

	edt::font_load loaded(const res::tag& tag, std::vector<res::tag> fallback = {}, bool kerning_left_out = false)
	{
		edt::font_load out;
		out.font = make_font(tag, std::move(fallback), kerning_left_out);
		out.keep = std::make_shared<int>(0);
		return out;
	}

	edt::font_load failed(std::string kind, std::string json_path, std::string reason, std::string resource = {})
	{
		edt::font_load out;
		res::diagnostic item;
		item.kind = std::move(kind);
		item.json_path = std::move(json_path);
		item.reason = std::move(reason);
		item.resource = std::move(resource);
		out.diagnostics.push_back(std::move(item));
		out.keep = std::make_shared<int>(0);
		return out;
	}

	edt::font_load pending()
	{
		edt::font_load out;
		out.pending = true;
		out.keep = std::make_shared<int>(0);
		return out;
	}

	std::vector<edt::problem> rows_of(const edt::problem_list& problems)
	{
		std::vector<edt::problem> rows;
		for (const edt::sourced_problem& item : problems.list()) {
			if (item.source == edt::font_problem_publisher::source) rows.push_back(item.item);
		}
		return rows;
	}

	// A fake resource system: what each tag is now, and how often each was asked for.
	struct fake_fonts
	{
		std::map<std::string, edt::font_load> loads;
		std::vector<res::tag> files;
		std::map<std::string, int> asked;
		std::map<std::string, std::string> stamps;
		int listed = 0;

		edt::font_problem_publisher::lister lister()
		{
			return [this] {
				++listed;
				return files;
			};
		}

		edt::font_problem_publisher::stamper stamper()
		{
			return [this](const res::tag& tag) {
				const auto it = stamps.find(std::string(tag.view()));
				return it == stamps.end() ? std::string{ "s" } : it->second;
			};
		}

		edt::font_problem_publisher::loader loader()
		{
			return [this](const res::tag& tag) {
				++asked[std::string(tag.view())];
				const auto it = loads.find(std::string(tag.view()));
				return it == loads.end() ? edt::font_load{} : it->second;
			};
		}
	};
}

BOOST_AUTO_TEST_SUITE(EdtFontProblems)

BOOST_AUTO_TEST_CASE(AFontThatDidNotLoad_IsAnErrorRowWithTheKindAndThePathOfTheDiagnostic)
{
	const res::tag tag = tag_of("bad");
	const auto rows = edt::font_problem_publisher::to_problems(tag, failed("schema", "/charset/0", "'U+zz' is not a range"), {});
	BOOST_REQUIRE_EQUAL(rows.size(), 1u);
	BOOST_TEST((rows[0].severity == edt::problem_severity::error));
	BOOST_TEST(rows[0].file == tag.view());
	BOOST_TEST(rows[0].code == "schema");
	BOOST_TEST(rows[0].message == "/charset/0: 'U+zz' is not a range");
}

BOOST_AUTO_TEST_CASE(ADiagnosticOfAnotherFile_NamesThatFile_AndAFailureWithoutOneStillGetsARow)
{
	const res::tag tag = tag_of("child");
	const auto parent = edt::font_problem_publisher::to_problems(tag, failed("load", "/source", "could not be loaded", "res://fonts/parent.font.desc"), {});
	BOOST_REQUIRE_EQUAL(parent.size(), 1u);
	BOOST_TEST(parent[0].message == "res://fonts/parent.font.desc: /source: could not be loaded");

	const auto none = edt::font_problem_publisher::to_problems(tag, edt::font_load{}, {});
	BOOST_REQUIRE_EQUAL(none.size(), 1u);
	BOOST_TEST((none[0].severity == edt::problem_severity::error));
	BOOST_TEST(!none[0].message.empty());
}

BOOST_AUTO_TEST_CASE(AFontStillLoading_HasNoRows)
{
	BOOST_TEST(edt::font_problem_publisher::to_problems(tag_of("slow"), pending(), {}).empty());
}

BOOST_AUTO_TEST_CASE(AFontWithoutItsKerning_IsAWarning_AFineOneHasNoRow)
{
	const res::tag tag = tag_of("plain");
	const auto fine = loaded(tag);
	BOOST_TEST(edt::font_problem_publisher::to_problems(tag, fine, [&](const res::tag&) { return fine.font; }).empty());

	const auto damaged = loaded(tag, {}, true);
	const auto rows = edt::font_problem_publisher::to_problems(tag, damaged, [&](const res::tag&) { return damaged.font; });
	BOOST_REQUIRE_EQUAL(rows.size(), 1u);
	BOOST_TEST((rows[0].severity == edt::problem_severity::warning));
	BOOST_TEST(rows[0].message.find("kerning") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AFallbackCycle_AndAFallbackThatDidNotLoad_AreWarningsOfTheFontThatNamesThem)
{
	const res::tag a = tag_of("a");
	const res::tag b = tag_of("b");
	const res::tag gone = tag_of("gone");
	std::map<std::string, std::shared_ptr<const rnd::font_resource>> fonts;
	fonts[std::string(a.view())] = make_font(a, { b });
	fonts[std::string(b.view())] = make_font(b, { a, gone });
	const rnd::font_lookup lookup = [&](const res::tag& tag) {
		const auto it = fonts.find(std::string(tag.view()));
		return it == fonts.end() ? nullptr : it->second;
	};
	const auto rows = edt::font_problem_publisher::to_problems(a, loaded(a, { b }), lookup);
	BOOST_REQUIRE_GE(rows.size(), 2u);
	BOOST_TEST(std::ranges::any_of(rows, [&](const edt::problem& row) {
		return row.message == std::format("font fallback cycle: {} -> {} -> {}", a.view(), b.view(), a.view());
	}));
	BOOST_TEST(std::ranges::any_of(rows, [&](const edt::problem& row) {
		return row.message == std::format("font '{}' is not loaded: it is left out of the fallback chain", gone.view());
	}));
	BOOST_TEST(rows.size() == 2u);
	BOOST_TEST(std::ranges::all_of(rows, [&](const edt::problem& row) { return row.file == a.view() && row.severity == edt::problem_severity::warning; }));
}

BOOST_AUTO_TEST_CASE(Follow_PublishesTheRows_ThenLeavesThemWhileNothingMoves)
{
	edt::problem_list problems;
	edt::font_problem_publisher publisher;
	fake_fonts fonts;
	const res::tag good = tag_of("good");
	const res::tag bad = tag_of("bad");
	fonts.files = { bad, good };
	fonts.loads[std::string(good.view())] = loaded(good);
	fonts.loads[std::string(bad.view())] = failed("load", "/source", "no such file");

	publisher.follow(problems, 1, fonts.lister(), fonts.loader(), fonts.stamper());
	BOOST_REQUIRE_EQUAL(rows_of(problems).size(), 1u);
	BOOST_TEST(rows_of(problems)[0].file == bad.view());
	const std::uint64_t generation = problems.generation();
	const int asked = fonts.asked[std::string(good.view())];

	publisher.follow(problems, 1, fonts.lister(), fonts.loader(), fonts.stamper());
	BOOST_TEST(problems.generation() == generation);
	BOOST_TEST(fonts.asked[std::string(good.view())] == asked);

	// The asset database moved but no file did: the good font is not loaded again, the failed one is (a file may have come meanwhile).
	publisher.follow(problems, 2, fonts.lister(), fonts.loader(), fonts.stamper());
	BOOST_TEST(problems.generation() == generation);
	BOOST_TEST(fonts.asked[std::string(good.view())] == asked);

	// The font was mended: the rows go.
	fonts.loads[std::string(bad.view())] = loaded(bad);
	publisher.follow(problems, 3, fonts.lister(), fonts.loader(), fonts.stamper());
	BOOST_TEST(rows_of(problems).empty());
	BOOST_TEST(problems.sources().empty());
}

BOOST_AUTO_TEST_CASE(AFontStillLoading_IsAskedAgainAtTheNextCall_AndJudgedOnceItSettles)
{
	edt::problem_list problems;
	edt::font_problem_publisher publisher;
	fake_fonts fonts;
	const res::tag slow = tag_of("slow");
	fonts.files = { slow };
	fonts.loads[std::string(slow.view())] = pending();

	publisher.follow(problems, 1, fonts.lister(), fonts.loader(), fonts.stamper());
	BOOST_TEST(publisher.loading());
	BOOST_TEST(rows_of(problems).empty());

	fonts.loads[std::string(slow.view())] = failed("load", "/source", "damaged");
	publisher.follow(problems, 1, fonts.lister(), fonts.loader(), fonts.stamper());
	BOOST_TEST(!publisher.loading());
	BOOST_REQUIRE_EQUAL(rows_of(problems).size(), 1u);
}

BOOST_AUTO_TEST_CASE(AFallbackStillLoading_IsNotTakenForAMissingOne)
{
	edt::problem_list problems;
	edt::font_problem_publisher publisher;
	fake_fonts fonts;
	const res::tag head = tag_of("head");
	const res::tag other = tag_of("other");
	fonts.files = { head };
	fonts.loads[std::string(head.view())] = loaded(head, { other });
	fonts.loads[std::string(other.view())] = pending();

	publisher.follow(problems, 1, fonts.lister(), fonts.loader(), fonts.stamper());
	BOOST_TEST(publisher.loading());
	BOOST_TEST(rows_of(problems).empty());

	fonts.loads[std::string(other.view())] = loaded(other);
	publisher.follow(problems, 1, fonts.lister(), fonts.loader(), fonts.stamper());
	BOOST_TEST(!publisher.loading());
	BOOST_TEST(rows_of(problems).empty());
}

BOOST_AUTO_TEST_CASE(MoreFontsThanTheLimit_AreOneRowThatCountsThem)
{
	edt::problem_list problems;
	edt::font_problem_publisher publisher;
	fake_fonts fonts;
	for (std::size_t i = 0; i < edt::font_problem_publisher::k_max_fonts + 6; ++i) {
		fonts.files.push_back(tag_of("f" + std::to_string(1000 + i)));
	}
	publisher.follow(problems, 1, fonts.lister(), fonts.loader(), fonts.stamper());
	std::size_t asked = 0;
	for (const auto& [name, count] : fonts.asked) asked += static_cast<std::size_t>(count);
	BOOST_TEST(asked == edt::font_problem_publisher::k_max_fonts);
	const auto rows = rows_of(problems);
	BOOST_REQUIRE(!rows.empty());
	BOOST_TEST(rows.back().message.find("6 more font file(s)") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AFontIsJudgedAgainOnlyWhenAFileItDependsOnChanged)
{
	edt::problem_list problems;
	edt::font_problem_publisher publisher;
	fake_fonts fonts;
	const res::tag head = tag_of("head");
	const res::tag other = tag_of("other");
	fonts.files = { head };
	fonts.loads[std::string(head.view())] = loaded(head, { other });
	fonts.loads[std::string(other.view())] = loaded(other);

	publisher.follow(problems, 1, fonts.lister(), fonts.loader(), fonts.stamper());
	publisher.follow(problems, 2, fonts.lister(), fonts.loader(), fonts.stamper());
	BOOST_TEST(fonts.asked[std::string(head.view())] == 1);

	fonts.stamps[std::string(head.view())] = "edited";
	publisher.follow(problems, 3, fonts.lister(), fonts.loader(), fonts.stamper());
	BOOST_TEST(fonts.asked[std::string(head.view())] == 2);

	// The fallback it looked at changed: the head is judged again, and finds the fallback broken.
	fonts.loads[std::string(other.view())] = failed("load", "/source", "damaged");
	fonts.stamps[std::string(other.view())] = "edited";
	publisher.follow(problems, 4, fonts.lister(), fonts.loader(), fonts.stamper());
	BOOST_TEST(fonts.asked[std::string(head.view())] == 3);
	BOOST_REQUIRE_EQUAL(rows_of(problems).size(), 1u);
	BOOST_TEST(rows_of(problems)[0].file == head.view());

	// A chain with a member that is not loaded has no verdict to keep: the head is judged at every revision.
	publisher.follow(problems, 5, fonts.lister(), fonts.loader(), fonts.stamper());
	BOOST_TEST(fonts.asked[std::string(head.view())] == 4);
}

BOOST_AUTO_TEST_CASE(AChainWithAMemberThatDidNotLoad_KeepsTheHandlesOfTheHeadAndTheChain)
{
	edt::problem_list problems;
	edt::font_problem_publisher publisher;
	fake_fonts fonts;
	const res::tag head = tag_of("head");
	const res::tag other = tag_of("other");
	fonts.files = { head };
	fonts.loads[std::string(head.view())] = loaded(head, { other });
	fonts.loads[std::string(other.view())] = failed("load", "/source", "damaged");
	publisher.follow(problems, 1, fonts.lister(), fonts.loader(), fonts.stamper());
	BOOST_TEST(fonts.loads[std::string(head.view())].keep.use_count() == 2);
	BOOST_TEST(fonts.loads[std::string(other.view())].keep.use_count() == 2);
}

BOOST_AUTO_TEST_CASE(WhileAFallbackIsLoading_TheHeadsHandleIsHeldToo)
{
	edt::problem_list problems;
	edt::font_problem_publisher publisher;
	fake_fonts fonts;
	const res::tag head = tag_of("head");
	const res::tag other = tag_of("other");
	fonts.files = { head };
	fonts.loads[std::string(head.view())] = loaded(head, { other });
	fonts.loads[std::string(other.view())] = pending();
	publisher.follow(problems, 1, fonts.lister(), fonts.loader(), fonts.stamper());
	BOOST_TEST(publisher.loading());
	BOOST_TEST(fonts.loads[std::string(head.view())].keep.use_count() == 2);
	BOOST_TEST(fonts.loads[std::string(other.view())].keep.use_count() == 2);

	fonts.loads[std::string(other.view())] = loaded(other);
	publisher.follow(problems, 1, fonts.lister(), fonts.loader(), fonts.stamper());
	BOOST_TEST(!publisher.loading());
	BOOST_TEST(fonts.loads[std::string(head.view())].keep.use_count() == 1);
}

BOOST_AUTO_TEST_CASE(OnlyAFontThatIsLoadingOrFailedIsKept_ALoadedOneIsNot)
{
	edt::problem_list problems;
	edt::font_problem_publisher publisher;
	fake_fonts fonts;
	const res::tag good = tag_of("good");
	const res::tag bad = tag_of("bad");
	const res::tag slow = tag_of("slow");
	fonts.files = { good, bad, slow };
	fonts.loads[std::string(good.view())] = loaded(good);
	fonts.loads[std::string(bad.view())] = failed("load", "/source", "damaged");
	fonts.loads[std::string(slow.view())] = pending();

	publisher.follow(problems, 1, fonts.lister(), fonts.loader(), fonts.stamper());
	BOOST_TEST(fonts.loads[std::string(good.view())].keep.use_count() == 1);
	BOOST_TEST(fonts.loads[std::string(bad.view())].keep.use_count() == 2);
	BOOST_TEST(fonts.loads[std::string(slow.view())].keep.use_count() == 2);
}

BOOST_AUTO_TEST_CASE(WhileOnlyAFontIsLoading_NothingIsListedAndNoOtherFontIsAsked)
{
	edt::problem_list problems;
	edt::font_problem_publisher publisher;
	fake_fonts fonts;
	const res::tag good = tag_of("good");
	const res::tag slow = tag_of("slow");
	fonts.files = { good, slow };
	fonts.loads[std::string(good.view())] = loaded(good);
	fonts.loads[std::string(slow.view())] = pending();

	publisher.follow(problems, 1, fonts.lister(), fonts.loader(), fonts.stamper());
	for (int pass = 0; pass < 5; ++pass) publisher.follow(problems, 1, fonts.lister(), fonts.loader(), fonts.stamper());
	BOOST_TEST(fonts.listed == 1);
	BOOST_TEST(fonts.asked[std::string(good.view())] == 1);
	BOOST_TEST(fonts.asked[std::string(slow.view())] == 6);
}

BOOST_AUTO_TEST_CASE(AFontThatIsReloading_KeepsItsRowsUntilItSettles)
{
	edt::problem_list problems;
	edt::font_problem_publisher publisher;
	fake_fonts fonts;
	const res::tag tag = tag_of("reloading");
	fonts.files = { tag };
	fonts.loads[std::string(tag.view())] = failed("load", "/source", "damaged");
	publisher.follow(problems, 1, fonts.lister(), fonts.loader(), fonts.stamper());
	BOOST_REQUIRE_EQUAL(rows_of(problems).size(), 1u);
	const std::uint64_t generation = problems.generation();

	fonts.loads[std::string(tag.view())] = pending();
	publisher.follow(problems, 2, fonts.lister(), fonts.loader(), fonts.stamper());
	BOOST_TEST(publisher.loading());
	BOOST_TEST(rows_of(problems).size() == 1u);
	BOOST_TEST(problems.generation() == generation);

	fonts.loads[std::string(tag.view())] = loaded(tag);
	publisher.follow(problems, 2, fonts.lister(), fonts.loader(), fonts.stamper());
	BOOST_TEST(rows_of(problems).empty());
}

BOOST_AUTO_TEST_CASE(AMissingFileReportedByTheDescAndByTheFile_IsOneRow)
{
	const res::tag tag = tag_of("twice");
	edt::font_load load = failed("load", "/source", "no such file");
	load.diagnostics.push_back(load.diagnostics.front());
	load.diagnostics.back().resource = "res://fonts/twice.ttf";
	load.diagnostics.back().kind = "io";
	BOOST_TEST(edt::font_problem_publisher::to_problems(tag, load, {}).size() == 1u);
}

BOOST_AUTO_TEST_CASE(ADiamondOfFallbacks_ReportsAMissingFontOnce)
{
	const res::tag head = tag_of("head");
	const res::tag left = tag_of("left");
	const res::tag right = tag_of("right");
	const res::tag gone = tag_of("gone");
	std::map<std::string, std::shared_ptr<const rnd::font_resource>> fonts;
	fonts[std::string(head.view())] = make_font(head, { left, right });
	fonts[std::string(left.view())] = make_font(left, { gone });
	fonts[std::string(right.view())] = make_font(right, { gone });
	const rnd::font_lookup lookup = [&](const res::tag& tag) {
		const auto it = fonts.find(std::string(tag.view()));
		return it == fonts.end() ? nullptr : it->second;
	};
	const auto rows = edt::font_problem_publisher::to_problems(head, loaded(head, { left, right }), lookup);
	BOOST_TEST(rows.size() == 1u);
}

BOOST_AUTO_TEST_CASE(MoreRowsThanTheLimit_AreCutAndCounted)
{
	edt::problem_list problems;
	edt::font_problem_publisher publisher;
	fake_fonts fonts;
	for (std::size_t i = 0; i < edt::font_problem_publisher::k_max_fonts; ++i) {
		const res::tag tag = tag_of("f" + std::to_string(1000 + i));
		fonts.files.push_back(tag);
		edt::font_load load = failed("load", "/a", "one");
		for (const char* pointer : { "/b", "/c", "/d" }) {
			res::diagnostic more = load.diagnostics.front();
			more.json_path = pointer;
			load.diagnostics.push_back(std::move(more));
		}
		fonts.loads[std::string(tag.view())] = std::move(load);
	}
	publisher.follow(problems, 1, fonts.lister(), fonts.loader(), fonts.stamper());
	const auto rows = rows_of(problems);
	BOOST_REQUIRE_EQUAL(rows.size(), edt::font_problem_publisher::k_max_rows + 1);
	const std::size_t all = edt::font_problem_publisher::k_max_fonts * 4;
	BOOST_TEST(rows.back().message == std::format("and {} more problem(s) of fonts", all - edt::font_problem_publisher::k_max_rows));
}

BOOST_AUTO_TEST_CASE(TheFallbacksCountInTheLimitOfLoads)
{
	edt::problem_list problems;
	edt::font_problem_publisher publisher;
	fake_fonts fonts;
	for (std::size_t i = 0; i < edt::font_problem_publisher::k_max_fonts; ++i) {
		const res::tag tag = tag_of("f" + std::to_string(1000 + i));
		const res::tag other = tag_of("extra" + std::to_string(1000 + i));
		fonts.files.push_back(tag);
		fonts.loads[std::string(tag.view())] = loaded(tag, { other });
		fonts.loads[std::string(other.view())] = loaded(other);
	}
	publisher.follow(problems, 1, fonts.lister(), fonts.loader(), fonts.stamper());
	std::size_t asked = 0;
	for (const auto& [name, count] : fonts.asked) asked += static_cast<std::size_t>(count);
	BOOST_TEST(asked <= edt::font_problem_publisher::k_max_fonts);
	const auto rows = rows_of(problems);
	BOOST_REQUIRE(!rows.empty());
	BOOST_TEST(std::ranges::any_of(rows, [](const edt::problem& row) { return row.message.find("were not looked at") != std::string::npos; }));
}

BOOST_AUTO_TEST_CASE(DropHandles_TouchesNoProblemList_AndLetsGoOfTheFonts)
{
	auto problems = std::make_unique<edt::problem_list>();
	edt::font_problem_publisher publisher;
	fake_fonts fonts;
	const res::tag bad = tag_of("bad");
	fonts.files = { bad };
	fonts.loads[std::string(bad.view())] = failed("load", "/source", "damaged");
	publisher.follow(*problems, 1, fonts.lister(), fonts.loader(), fonts.stamper());
	BOOST_TEST(fonts.loads[std::string(bad.view())].keep.use_count() == 2);

	problems.reset();
	publisher.drop_handles();
	BOOST_TEST(fonts.loads[std::string(bad.view())].keep.use_count() == 1);
}

BOOST_AUTO_TEST_CASE(TheSource_IsItsOwn_OtherRowsOfFontsLiveBesideIt)
{
	edt::problem_list problems;
	edt::problem atlas;
	atlas.message = "atlas full";
	problems.set("fonts.atlas", { atlas });
	edt::font_problem_publisher publisher;
	fake_fonts fonts;
	const res::tag bad = tag_of("bad");
	fonts.files = { bad };
	fonts.loads[std::string(bad.view())] = failed("load", "/source", "damaged");
	publisher.follow(problems, 1, fonts.lister(), fonts.loader(), fonts.stamper());
	publisher.clear(problems);
	BOOST_REQUIRE_EQUAL(problems.size(), 1u);
	BOOST_TEST(problems.list()[0].source == "fonts.atlas");
}

BOOST_AUTO_TEST_CASE(Clear_DropsTheRows_AndTheNextFollowStartsOver)
{
	edt::problem_list problems;
	edt::font_problem_publisher publisher;
	fake_fonts fonts;
	const res::tag bad = tag_of("bad");
	fonts.files = { bad };
	fonts.loads[std::string(bad.view())] = failed("load", "/source", "damaged");
	publisher.follow(problems, 1, fonts.lister(), fonts.loader(), fonts.stamper());
	BOOST_REQUIRE_EQUAL(rows_of(problems).size(), 1u);
	publisher.clear(problems);
	BOOST_TEST(rows_of(problems).empty());
	publisher.follow(problems, 1, fonts.lister(), fonts.loader(), fonts.stamper());
	BOOST_TEST(rows_of(problems).size() == 1u);
}

// #1715: the `__parent` chain of a font past its first parent: each desc asked for its parent, a cycle and a chain too long cut.
BOOST_AUTO_TEST_CASE(TheParentChainOfAFont_IsWalkedNearestFirst_UntilADescWithoutAParent)
{
	const res::tag self = tag_of("self");
	const res::tag parent = tag_of("p");
	const res::tag grandparent = tag_of("g");
	const res::tag great = tag_of("gg");
	const std::map<std::string, res::tag> parents{ { std::string(parent.view()), grandparent }, { std::string(grandparent.view()), great } };
	const edt::font_parent_lookup lookup = [&](const res::tag& tag) {
		edt::font_parent_step step;
		if (const auto found = parents.find(std::string(tag.view())); found != parents.end()) step.parent = found->second;
		return step;
	};
	const edt::font_ancestry chain = edt::font_ancestors(self, parent, lookup);
	BOOST_TEST((chain.tags == std::vector<res::tag>{ parent, grandparent, great }));
	BOOST_TEST(!chain.pending);
	BOOST_TEST(edt::font_ancestors(self, res::tag{}, lookup).tags.empty(), "no parent: nothing");
}

BOOST_AUTO_TEST_CASE(ACycleOfParents_IsCutAtTheFirstRepeat_AndNeverLoops)
{
	const res::tag self = tag_of("self");
	const res::tag a = tag_of("a");
	const res::tag b = tag_of("b");
	// self -> a -> b -> a, and a chain that comes back to the font itself.
	const std::map<std::string, res::tag> loop{ { std::string(a.view()), b }, { std::string(b.view()), a } };
	const edt::font_ancestry looped = edt::font_ancestors(self, a, [&](const res::tag& tag) {
		edt::font_parent_step step;
		if (const auto found = loop.find(std::string(tag.view())); found != loop.end()) step.parent = found->second;
		return step;
	});
	BOOST_TEST((looped.tags == std::vector<res::tag>{ a, b }), "each once");

	const edt::font_ancestry back_to_self = edt::font_ancestors(self, a, [&](const res::tag& tag) {
		edt::font_parent_step step;
		if (tag == a) step.parent = self;
		return step;
	});
	BOOST_TEST((back_to_self.tags == std::vector<res::tag>{ a }), "the font itself is not its own ancestor");
}

BOOST_AUTO_TEST_CASE(AChainLongerThanTheLimit_IsCutAtIt_AndADescStillLoadingStopsTheWalkAndSaysSo)
{
	const res::tag self = tag_of("self");
	const auto numbered = [](std::size_t index) { return tag_of(std::format("chain{}", index)); };
	const edt::font_ancestry long_chain = edt::font_ancestors(self, numbered(0), [&](const res::tag& tag) {
		edt::font_parent_step step;
		for (std::size_t i = 0; i < 100; ++i) {
			if (tag == numbered(i)) step.parent = numbered(i + 1);
		}
		return step;
	});
	BOOST_REQUIRE_EQUAL(long_chain.tags.size(), edt::k_max_font_ancestors);
	BOOST_TEST((long_chain.tags.front() == numbered(0)));
	BOOST_TEST((long_chain.tags.back() == numbered(edt::k_max_font_ancestors - 1)));

	const edt::font_ancestry pending = edt::font_ancestors(self, numbered(0), [&](const res::tag& tag) {
		edt::font_parent_step step;
		if (tag == numbered(1)) step.pending = true;
		else step.parent = numbered(1);
		return step;
	});
	BOOST_TEST((pending.tags == std::vector<res::tag>{ numbered(0), numbered(1) }), "up to the desc that is loading");
	BOOST_TEST(pending.pending);
}

BOOST_AUTO_TEST_SUITE_END()
