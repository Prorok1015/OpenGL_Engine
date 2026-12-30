#include <boost/test/unit_test.hpp>
#include <snk/game_cook/gck_report.h>
#include <boost/json.hpp>
#include <chrono>
#include <string>

namespace {

gck::cook_report sample()
{
	gck::cook_report report;
	report.status = gck::cook_status::failed;
	report.project = "Game";
	report.pack_size = 3'000'000;
	report.elapsed = std::chrono::milliseconds{ 1500 };
	report.files = { { "res://a.desc", "world_desc", 100, "start_scene", 400 },
		{ "res://b|c.png", "png", 2'000'000, "res://a.desc", 5'000'000, "BC7" } };
	report.textures_compressed = 1;
	report.unreached = { "res://config/game.desc" };
	report.removed_overrides = { { "res://a.desc", "/root/overrides/0", "node 5 is gone" } };
	report.problems = {
		{ gck::severity::error, gck::problem_kind::missing_reference, "res://a.desc", "/worlds/0", "no file at res://x.desc",
			{ "res://main.desc", "res://a.desc" } },
		{ gck::severity::warning, gck::problem_kind::raw_model, "res://m.glb", "", "a raw model", { "res://m.glb" } },
	};
	return report;
}

}

BOOST_AUTO_TEST_SUITE(GameCookReport)

BOOST_AUTO_TEST_CASE(AProblemNamesItsPlaceAndTheWayToIt)
{
	const gck::cook_report report = sample();
	BOOST_TEST(gck::to_text(report.problems[0])
		== "error: res://a.desc /worlds/0: no file at res://x.desc (res://main.desc -> res://a.desc)");
	BOOST_TEST(gck::to_text(report.problems[1]) == "warning: res://m.glb: a raw model");
	BOOST_TEST(report.count(gck::severity::error) == 1u);
	BOOST_TEST(report.count(gck::severity::warning) == 1u);
}

BOOST_AUTO_TEST_CASE(TheJsonHoldsEveryList)
{
	const boost::json::value json = boost::json::parse(gck::report_json(sample()));
	BOOST_TEST((json.at("status") == "failed"));
	BOOST_TEST((json.at("pack_size") == 3'000'000));
	BOOST_TEST((json.at_pointer("/problems/0/kind") == "missing_reference"));
	BOOST_TEST((json.at_pointer("/problems/0/chain/1") == "res://a.desc"));
	BOOST_TEST((json.at_pointer("/files/1/reached_by") == "res://a.desc"));
	BOOST_TEST((json.at_pointer("/files/1/size") == 2'000'000));
	BOOST_TEST((json.at_pointer("/files/1/raw_size") == 5'000'000));
	BOOST_TEST((json.at_pointer("/files/1/texture") == "BC7"));
	BOOST_TEST(!json.at_pointer("/files/0").as_object().contains("texture"));
	BOOST_TEST((json.at_pointer("/textures/compressed") == 1));
	const auto read_back = gck::report_from_json(gck::report_json(sample()));
	BOOST_REQUIRE(read_back.has_value());
	BOOST_TEST(gck::report_json(*read_back) == gck::report_json(sample()));
	BOOST_TEST((json.at_pointer("/unreached/0") == "res://config/game.desc"));
	BOOST_TEST((json.at_pointer("/removed_overrides/0/what") == "node 5 is gone"));
}

BOOST_AUTO_TEST_CASE(TheSummaryListsTheLargestFirstAndEscapesNames)
{
	gck::cook_report cooked = sample();
	BOOST_TEST(gck::report_markdown(cooked).find("Largest files") == std::string::npos);
	cooked.status = gck::cook_status::ok;
	const std::string text = gck::report_markdown(cooked);
	const std::size_t big = text.find("| res://b\\|c.png | 2.00 MB | res://a.desc |");
	const std::size_t small = text.find("| res://a.desc | 0.00 MB | start_scene |");
	BOOST_REQUIRE(big != std::string::npos);
	BOOST_REQUIRE(small != std::string::npos);
	BOOST_TEST(big < small);
	BOOST_TEST(text.find("1 textures are compressed for the GPU, 0 of them") != std::string::npos);
	BOOST_TEST(text.find("| png | 1 | 5.00 MB | 2.00 MB |") != std::string::npos);
	BOOST_TEST(text.find("- res://config/game.desc") != std::string::npos);
	BOOST_TEST(text.find("Errors: 1, warnings: 1") != std::string::npos);
}

BOOST_AUTO_TEST_SUITE_END()
