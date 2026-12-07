#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include <snk/desc/desc_describe.h>
#include <snk/desc/desc_system.h>
#include <snk/render/text/rnd_font_desc.h>
#include <boost/json.hpp>
#include <memory>
#include <string>

// #1652: the file format of font_desc v1 as the desc system reads and writes it. No FreeType here.

namespace
{
	namespace json = boost::json;

	struct font_desc_env : test_util::ram_res_env
	{
		font_desc_env()
		{
			descs = std::make_unique<desc::desc_system>(*rs);
			descs->register_document<rnd::font_desc>("font_desc");
		}

		~font_desc_env()
		{
			descs->unregister_desc("font_desc");
			descs.reset();
			rs.reset();
		}

		rnd::font_desc read(std::string_view text)
		{
			rnd::font_desc font;
			font.deserialize(*descs, json::parse(text).as_object());
			return font;
		}

		json::object write(const rnd::font_desc& font)
		{
			json::object out;
			font.serialize(out);
			return out;
		}

		std::unique_ptr<desc::desc_system> descs;
	};
}

BOOST_FIXTURE_TEST_SUITE(RndFontDescFormat, font_desc_env)

BOOST_AUTO_TEST_CASE(AFileWithOnlyASource_HasTheDefaults_AndWritesNothingElse)
{
	const rnd::font_desc font = read(R"({"__type":"font_desc","__version":1,"source":"res://fonts/a.ttf"})");
	BOOST_TEST(font.source.view() == "res://fonts/a.ttf");
	BOOST_TEST(font.face_index == 0);
	BOOST_TEST(font.line_height == 1.f);
	BOOST_TEST(font.fallback.empty());
	BOOST_CHECK(font.charset == rnd::default_font_charset());

	const json::object out = write(font);
	BOOST_TEST(out.contains("source"));
	for (const char* default_field : { "face_index", "charset", "fallback", "line_height" }) {
		BOOST_TEST(!out.contains(default_field), default_field);
	}
}

BOOST_AUTO_TEST_CASE(ACharsetInAnyCaseOfHex_IsWrittenWithUpperCaseHex)
{
	const rnd::font_desc font = read(R"({"__type":"font_desc","__version":1,"source":"res://fonts/a.ttf","charset":["U+0041-005a","U+00e9","U+2019"]})");
	BOOST_REQUIRE_EQUAL(font.charset.size(), 3u);
	BOOST_TEST(font.charset[0] == "U+0041-005A");
	BOOST_TEST(font.charset[1] == "U+00E9");
	BOOST_TEST(font.charset[2] == "U+2019");
	const json::object out = write(font);
	BOOST_REQUIRE(out.contains("charset"));
	BOOST_TEST(json::serialize(out.at("charset")) == R"(["U+0041-005A","U+00E9","U+2019"])");
}

BOOST_AUTO_TEST_CASE(AnEntryThatDoesNotReadWell_IsKeptAsWritten_ForTheAdapterToRefuse)
{
	const rnd::font_desc font = read(R"({"__type":"font_desc","__version":1,"source":"res://fonts/a.ttf","charset":["u+0041","U+zz"]})");
	BOOST_REQUIRE_EQUAL(font.charset.size(), 2u);
	BOOST_TEST(font.charset[0] == "u+0041");
	BOOST_TEST(font.charset[1] == "U+zz");
	std::vector<rnd::codepoint_range> ranges;
	const auto problem = rnd::check_font_desc(font, res::tag{ "res://fonts/b.font.desc" }, ranges);
	BOOST_REQUIRE(problem);
	BOOST_TEST(problem->json_path == "/charset/0");
}

BOOST_AUTO_TEST_CASE(EveryFieldThatIsNotTheDefault_IsWritten_AndReadBackTheSame)
{
	const rnd::font_desc font = read(R"({"__type":"font_desc","__version":1,"source":"res://fonts/a.ttf","face_index":2,"charset":["U+0041"],
		"fallback":["res://fonts/b.font.desc","res://fonts/c.font.desc"],"line_height":1.25})");
	const json::object out = write(font);
	for (const char* field : { "source", "face_index", "charset", "fallback", "line_height" }) {
		BOOST_TEST(out.contains(field), field);
	}
	json::object again = out;
	again["__type"] = "font_desc";
	again["__version"] = 1;
	const rnd::font_desc back = read(json::serialize(again));
	BOOST_TEST(back.source.view() == font.source.view());
	BOOST_TEST(back.face_index == 2);
	BOOST_CHECK(back.charset == font.charset);
	BOOST_REQUIRE_EQUAL(back.fallback.size(), 2u);
	BOOST_TEST(back.fallback[1].view() == "res://fonts/c.font.desc");
	BOOST_TEST(back.line_height == 1.25f);
	BOOST_TEST(json::serialize(write(back)) == json::serialize(out));
}

BOOST_AUTO_TEST_CASE(AnEmptyCharsetInTheFile_IsNotTheDefault)
{
	const rnd::font_desc font = read(R"({"__type":"font_desc","__version":1,"source":"res://fonts/a.ttf","charset":[]})");
	BOOST_TEST(font.charset.empty());
	std::vector<rnd::codepoint_range> ranges;
	const auto problem = rnd::check_font_desc(font, res::tag{ "res://fonts/b.font.desc" }, ranges);
	BOOST_REQUIRE(problem);
	BOOST_TEST(problem->json_path == "/charset");
}

BOOST_AUTO_TEST_SUITE_END()
