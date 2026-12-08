#include <boost/test/unit_test.hpp>
#include "controller/edt_font_status.h"
#include "controller/edt_text_commands.h"
#include "rnd_test_fonts.hpp"
#include "test_scene_env.hpp"
#include <snk/command/cmd_registry.h>
#include <snk/common/ds/ds_store.hpp>
#include <snk/render/text/rnd_text_services.h>
#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>
#include <cmath>
#include <string>
#include <vector>

// text.measure of the agent and the font status the Inspector shows (#1658, EPIC-68 section 4.10): the size of a text before it is drawn. Fonts are ".tfont" files read by
// test_fonts::tfont_adapter on tasks the test runs itself: no FreeType.

BOOST_TEST_DONT_PRINT_LOG_VALUE(cmd::agent_category)

namespace json = boost::json;

namespace {

bool same(double a, double b)
{
	return std::fabs(a - b) <= 1e-4 * std::max(1.0, std::fabs(b));
}

struct text_command_fixture : test_util::scene_env
{
	text_command_fixture()
	{
		rs->registrate_adapter<test_fonts::tfont_adapter>(test_fonts::tfont_adapter::INFO);
		services.construct<rnd::text_services>(*rs);
		edt::register_text_commands(commands, services, registrations);
		font = put("a.tfont", "glyph 32 250\nglyph 65 600\nglyph 66 700\n");
	}

	~text_command_fixture()
	{
		registrations.clear();
		services.destruct<rnd::text_services>();
		rs->unregistrate_adapter(test_fonts::tfont_adapter::INFO);
	}

	cmd::result call(const std::string& args, const cmd::origin& from = cmd::origin::agent("s"))
	{
		return commands.invoke("text.measure", json::parse(args), from);
	}

	std::string with_font(const std::string& rest) const
	{
		return "{\"font\":\"" + std::string(font.view()) + "\"," + rest + "}";
	}

	ds::app_data_storage services;
	cmd::command_registry commands;
	std::vector<edt::registration> registrations;
	res::tag font;
};

}

BOOST_FIXTURE_TEST_SUITE(EdtTextCommandsTests, text_command_fixture)

BOOST_AUTO_TEST_CASE(TheCommand_IsReadOnly_AndClosedToExtraKeys)
{
	const cmd::command_desc* command = commands.find("text.measure");
	BOOST_REQUIRE(command != nullptr);
	BOOST_CHECK(!command->mutates);
	BOOST_CHECK((command->category == cmd::agent_category::read));
	BOOST_CHECK(!command->args_schema.as_object().at("additionalProperties").as_bool());
	BOOST_CHECK(!call(R"({"text":"A","colour":"red"})").ok);
	BOOST_CHECK(!call(R"({"size":10})").ok);
}

BOOST_AUTO_TEST_CASE(WhileTheFontLoads_TheAnswerIsNotReady_ThenItGivesTheSize)
{
	const cmd::result loading = call(with_font(R"("text":"AB","size":10)"));
	BOOST_REQUIRE_MESSAGE(loading.ok, loading.error);
	BOOST_CHECK(!loading.value.at("ready").as_bool());
	BOOST_CHECK(loading.value.as_object().contains("note"));

	pump();
	const cmd::result ready = call(with_font(R"("text":"AB","size":10)"));
	BOOST_REQUIRE_MESSAGE(ready.ok, ready.error);
	BOOST_CHECK(ready.value.at("ready").as_bool());
	BOOST_CHECK(!ready.value.at("font_missing").as_bool());
	BOOST_CHECK(!ready.value.at("truncated").as_bool());
	BOOST_CHECK_EQUAL(ready.value.at("lines").as_int64(), 1);
	const json::array& size = ready.value.at("size").as_array();
	BOOST_REQUIRE_EQUAL(size.size(), 2u);
	BOOST_CHECK(same(size[0].as_double(), 13.0));
	BOOST_CHECK(same(size[1].as_double(), 10.0));
}

BOOST_AUTO_TEST_CASE(TheBoxTheWrapAndTheLimit_ReachTheLayout)
{
	(void)call(with_font(R"("text":"AA AA AA","size":10,"box":[13,0])"));
	pump();
	const cmd::result words = call(with_font(R"("text":"AA AA AA","size":10,"box":[13,0],"wrap":"word")"));
	BOOST_REQUIRE_MESSAGE(words.ok, words.error);
	BOOST_CHECK_EQUAL(words.value.at("lines").as_int64(), 3);
	const cmd::result none = call(with_font(R"("text":"AA AA AA","size":10,"box":[13,0],"wrap":"none")"));
	BOOST_CHECK_EQUAL(none.value.at("lines").as_int64(), 1);
	const cmd::result cut = call(with_font(R"("text":"AA AA AA","size":10,"box":[13,0],"max_lines":2,"overflow":"ellipsis")"));
	BOOST_CHECK_EQUAL(cut.value.at("lines").as_int64(), 2);
	BOOST_CHECK(cut.value.at("truncated").as_bool());
}

BOOST_AUTO_TEST_CASE(AFontThatIsNotThere_IsFontMissing_NotASize)
{
	const std::string args = R"({"font":"memory://t/none.tfont","text":"AB"})";
	(void)call(args);
	pump();
	const cmd::result answer = call(args);
	BOOST_REQUIRE_MESSAGE(answer.ok, answer.error);
	BOOST_CHECK(answer.value.at("ready").as_bool());
	BOOST_CHECK(answer.value.at("font_missing").as_bool());
	BOOST_CHECK(answer.value.at("note").is_string());
}

BOOST_AUTO_TEST_CASE(AFontDescOfTheProject_IsAccepted_ThoughItIsNotThere)
{
	const std::string args = R"({"font":"res://fonts/Nothing.font.desc","text":"AB"})";
	const cmd::result first = call(args);
	BOOST_REQUIRE_MESSAGE(first.ok, first.error);
	BOOST_CHECK(first.value.as_object().contains("ready"));
}

BOOST_AUTO_TEST_CASE(AStorageWithoutTextServices_AnswersNotReady)
{
	ds::app_data_storage empty;
	cmd::command_registry other;
	std::vector<edt::registration> held;
	edt::register_text_commands(other, empty, held);
	const cmd::result answer = other.invoke("text.measure", json::parse(R"({"text":"AB"})"), cmd::origin::agent("s"));
	BOOST_REQUIRE_MESSAGE(answer.ok, answer.error);
	BOOST_CHECK(!answer.value.at("ready").as_bool());
}

BOOST_AUTO_TEST_CASE(AnArgumentThatIsWrong_IsRefusedWithItsName)
{
	const std::vector<std::pair<std::string, std::string>> wrong{
		{ R"({"text":"A","size":0})", "size" },
		{ R"({"text":"A","size":-1})", "size" },
		{ R"({"text":"A","size":"big"})", "size" },
		{ R"({"text":"A","line_spacing":0})", "line_spacing" },
		{ R"({"text":"A","box":[1]})", "box" },
		{ R"({"text":"A","box":[1,-2]})", "box" },
		{ R"({"text":"A","max_lines":-1})", "max_lines" },
		{ R"({"text":"A","wrap":"sideways"})", "wrap" },
		{ R"({"text":"A","overflow":3})", "overflow" },
		{ R"({"text":"A","align_h":"up"})", "align_h" },
		{ R"({"text":"A","font":"C:/Windows/Fonts/a.font.desc"})", "font" },
		{ R"({"text":"A","font":"res://../x.font.desc"})", "font" },
		{ R"({"text":"A","font":"file:///etc/passwd"})", "font" },
		{ R"({"text":"A","font":"res://fonts/a.ttf"})", "font" },
		{ R"({"text":"A","font":"res:///fonts/a.font.desc"})", "font" },
		{ R"({"text":"A","font":"res://c:/a.font.desc"})", "font" },
		{ R"({"text":"A","font":"engine://fonts/%2e%2e/a.font.desc"})", "font" },
		{ R"({"text":"A","font":"res://"})", "font" },
	};
	for (const auto& [args, name] : wrong) {
		BOOST_TEST_CONTEXT(args)
		{
			const cmd::result answer = call(args);
			BOOST_CHECK(!answer.ok);
			BOOST_CHECK_EQUAL(answer.code, cmd::codes::invalid_args);
			BOOST_CHECK_MESSAGE(answer.error.find(name) != std::string::npos, answer.error);
		}
	}
	const std::string big(70 * 1024, 'x');
	BOOST_CHECK(!call(R"({"text":")" + big + R"("})").ok);
}

BOOST_AUTO_TEST_CASE(TheFontStatus_FollowsTheLoad_AndSaysWhenTheFontIsMissing)
{
	const edt::font_status loading = edt::font_status_of(services, font.view());
	BOOST_CHECK((loading.kind == edt::font_status_kind::loading));
	pump();
	const edt::font_status ready = edt::font_status_of(services, font.view());
	BOOST_CHECK((ready.kind == edt::font_status_kind::ready));
	BOOST_CHECK(!ready.text.empty());

	(void)edt::font_status_of(services, "memory://t/none.tfont");
	pump();
	const edt::font_status missing = edt::font_status_of(services, "memory://t/none.tfont");
	BOOST_CHECK((missing.kind == edt::font_status_kind::missing));
	BOOST_CHECK(missing.text.find("Problems") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(TheFontStatus_OfAnEmptyTag_IsAboutTheDefaultFont)
{
	const edt::font_status first = edt::font_status_of(services, "");
	BOOST_CHECK(!first.text.empty());
	ds::app_data_storage empty;
	const edt::font_status none = edt::font_status_of(empty, "");
	BOOST_CHECK((none.kind == edt::font_status_kind::unavailable));
	BOOST_CHECK(!none.text.empty());
}

BOOST_AUTO_TEST_SUITE_END()
