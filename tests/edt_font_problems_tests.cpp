#include <boost/test/unit_test.hpp>
#include "edt_font_problems.h"
#include <snk/editor/edt_problem_list.h>
#include <snk/render/text/rnd_font_resource.h>
#include <algorithm>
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
		return out;
	}

	edt::font_load pending()
	{
		edt::font_load out;
		out.pending = true;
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

		edt::font_problem_publisher::lister lister()
		{
			return [this] { return files; };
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
	BOOST_TEST(std::ranges::any_of(rows, [](const edt::problem& row) { return row.message.find("cycle") != std::string::npos; }));
	BOOST_TEST(std::ranges::any_of(rows, [&](const edt::problem& row) { return row.message.find("gone.font.desc") != std::string::npos; }));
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

	publisher.follow(problems, 1, fonts.lister(), fonts.loader());
	BOOST_REQUIRE_EQUAL(rows_of(problems).size(), 1u);
	BOOST_TEST(rows_of(problems)[0].file == bad.view());
	const std::uint64_t generation = problems.generation();
	const int asked = fonts.asked[std::string(good.view())];

	publisher.follow(problems, 1, fonts.lister(), fonts.loader());
	BOOST_TEST(problems.generation() == generation);
	BOOST_TEST(fonts.asked[std::string(good.view())] == asked);

	// The asset database moved but the font did not change: the same rows are not set again.
	publisher.follow(problems, 2, fonts.lister(), fonts.loader());
	BOOST_TEST(problems.generation() == generation);
	BOOST_TEST(fonts.asked[std::string(good.view())] == asked + 1);

	// The font was mended: the rows go.
	fonts.loads[std::string(bad.view())] = loaded(bad);
	publisher.follow(problems, 3, fonts.lister(), fonts.loader());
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

	publisher.follow(problems, 1, fonts.lister(), fonts.loader());
	BOOST_TEST(publisher.loading());
	BOOST_TEST(rows_of(problems).empty());

	fonts.loads[std::string(slow.view())] = failed("load", "/source", "damaged");
	publisher.follow(problems, 1, fonts.lister(), fonts.loader());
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

	publisher.follow(problems, 1, fonts.lister(), fonts.loader());
	BOOST_TEST(publisher.loading());
	BOOST_TEST(rows_of(problems).empty());

	fonts.loads[std::string(other.view())] = loaded(other);
	publisher.follow(problems, 1, fonts.lister(), fonts.loader());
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
	publisher.follow(problems, 1, fonts.lister(), fonts.loader());
	std::size_t asked = 0;
	for (const auto& [name, count] : fonts.asked) asked += static_cast<std::size_t>(count);
	BOOST_TEST(asked == edt::font_problem_publisher::k_max_fonts);
	const auto rows = rows_of(problems);
	BOOST_REQUIRE(!rows.empty());
	BOOST_TEST(rows.back().message.find("6 more font file(s)") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(Clear_DropsTheRows_AndTheNextFollowStartsOver)
{
	edt::problem_list problems;
	edt::font_problem_publisher publisher;
	fake_fonts fonts;
	const res::tag bad = tag_of("bad");
	fonts.files = { bad };
	fonts.loads[std::string(bad.view())] = failed("load", "/source", "damaged");
	publisher.follow(problems, 1, fonts.lister(), fonts.loader());
	BOOST_REQUIRE_EQUAL(rows_of(problems).size(), 1u);
	publisher.clear(problems);
	BOOST_TEST(rows_of(problems).empty());
	publisher.follow(problems, 1, fonts.lister(), fonts.loader());
	BOOST_TEST(rows_of(problems).size() == 1u);
}

BOOST_AUTO_TEST_SUITE_END()
