#define BOOST_TEST_DYN_LINK
#include <boost/test/unit_test.hpp>
#include "search/edt_search_commands.h"
#include <snk/command/cmd_registry.h>
#include <boost/json/parse.hpp>
#include <string>
#include <vector>

// search.query and search.reveal of the agent, the offers they leave for the person, and search_index::find (#1512).

BOOST_TEST_DONT_PRINT_LOG_VALUE(cmd::agent_category)
BOOST_TEST_DONT_PRINT_LOG_VALUE(cmd::danger)

namespace json = boost::json;

namespace {

edt::search_result asset_result(std::string id, std::string title, std::function<bool()> reveal)
{
	edt::search_result result;
	result.id = std::move(id);
	result.title = std::move(title);
	result.kind = edt::search_kind::asset;
	result.path = { "Assets", "C:\\Users\\me\\rock" };
	result.reveal = std::move(reveal);
	return result;
}

struct search_command_fixture
{
	search_command_fixture()
	{
		source = index.add_source({ .name = "Things", .revision = [this] { return revision; },
			.collect = [this](const edt::search_emit& emit) {
				emit(asset_result("res://rock.png", "rock", [this] { ++revealed; return reveal_works; }));
				edt::search_result field;
				field.id = "f";
				field.title = "rock field";
				field.kind = edt::search_kind::field;
				emit(std::move(field));
				edt::search_result panel = asset_result("p", "rock window", [] { return true; });
				panel.kind = edt::search_kind::panel;
				panel.path = { "View" };
				emit(std::move(panel));
				edt::search_result command;
				command.id = "c";
				command.title = "rock command";
				command.kind = edt::search_kind::command;
				command.command = "rock.run";
				emit(std::move(command));
			} });
		filter.visible = [](std::string_view, const cmd::origin&) { return true; };
		filter.redact = [](std::string_view text, const cmd::origin& from) {
			return from.kind == cmd::origin_kind::ui ? std::string(text) : std::string(text.find("C:\\") != std::string_view::npos ? "<path>" : std::string(text));
		};
		edt::register_search_commands(registry, edt::search_command_ports{ .index = index, .log_filter = &filter,
			.lock_reason = [this] { return lock; },
			.go_to = edt::go_to_ports{ .run_command = [this](const std::string& id) { ran.push_back(id); return true; },
				.focus_window = [this](const std::string& title) { focused.push_back(title); } },
			.offers = &offers }, registrations);
	}

	cmd::result call(std::string_view id, std::string_view args, const cmd::origin& from)
	{
		return registry.invoke(id, json::parse(args), from);
	}

	edt::search_index index;
	cmd::log_read_filter filter;
	edt::search_offers offers;
	cmd::command_registry registry;
	std::vector<edt::registration> registrations;
	edt::registration source;
	std::uint64_t revision = 1;
	std::string lock;
	int revealed = 0;
	bool reveal_works = true;
	std::vector<std::string> ran;
	std::vector<std::string> focused;
};

}

BOOST_AUTO_TEST_SUITE(EdtSearchCommandsTests)

BOOST_AUTO_TEST_CASE(TheIndexFindsAResultByItsSourceAndId_AndNotAGoneOne)
{
	edt::search_index index;
	std::uint64_t revision = 1;
	bool two = false;
	auto source = index.add_source({ .name = "S", .revision = [&revision] { return revision; },
		.collect = [&two](const edt::search_emit& emit) {
			edt::search_result one;
			one.id = "1";
			one.title = "one";
			emit(std::move(one));
			if (two) {
				edt::search_result second;
				second.id = "2";
				second.title = "two";
				emit(std::move(second));
			}
		} });
	BOOST_TEST(index.find("S", "1").has_value());
	BOOST_TEST(!index.find("S", "2").has_value());
	BOOST_TEST(!index.find("Other", "1").has_value());
	two = true;
	++revision;
	BOOST_TEST(index.find("S", "2").has_value());
	source.reset();
	BOOST_TEST(!index.find("S", "1").has_value());
}

BOOST_FIXTURE_TEST_CASE(SearchQuery_IsReadOnly_ShowsTheKindsAndRedactsPathsForTheAgent, search_command_fixture)
{
	const cmd::command_desc* query = registry.find("search.query");
	BOOST_TEST_REQUIRE(query != nullptr);
	BOOST_TEST(query->category == cmd::agent_category::read);
	BOOST_TEST(!query->mutates);
	BOOST_TEST(query->risk == cmd::danger::none);

	const cmd::result agent = call("search.query", R"({"text":"rock"})", cmd::origin::agent("s1"));
	BOOST_REQUIRE(agent.ok);
	const json::array& results = agent.value.at("results").as_array();
	BOOST_TEST_REQUIRE(results.size() == 4u);
	bool navigable_asset = false, field_not_navigable = false;
	for (const json::value& each : results) {
		const json::object& result = each.as_object();
		if (result.at("kind").as_string() == "asset") {
			navigable_asset = result.at("navigable").as_bool();
			BOOST_TEST(result.at("path").as_array()[1].as_string() == "<path>");
			BOOST_TEST(result.at("id").as_string() == "res://rock.png");
		}
		if (result.at("kind").as_string() == "field") field_not_navigable = !result.at("navigable").as_bool();
	}
	BOOST_TEST(navigable_asset);
	BOOST_TEST(field_not_navigable);

	const cmd::result person = call("search.query", R"({"text":"rock"})", cmd::origin::ui());
	BOOST_REQUIRE(person.ok);
	for (const json::value& each : person.value.at("results").as_array()) {
		if (each.at("kind").as_string() == "asset") BOOST_TEST(each.at("path").as_array()[1].as_string() == "C:\\Users\\me\\rock");
	}
	BOOST_TEST(revealed == 0);
	BOOST_TEST(focused.empty());
}

BOOST_FIXTURE_TEST_CASE(SearchQuery_RefusesABadCall_AndLimitsTheAnswer, search_command_fixture)
{
	BOOST_TEST(call("search.query", R"({"text":""})", cmd::origin::agent("s1")).code == cmd::codes::invalid_args);
	BOOST_TEST(call("search.query", R"({})", cmd::origin::agent("s1")).code == cmd::codes::invalid_args);
	BOOST_TEST(call("search.query", R"({"text":"rock","limit":0})", cmd::origin::agent("s1")).code == cmd::codes::invalid_args);
	BOOST_TEST(call("search.query", R"({"text":"rock","limit":51})", cmd::origin::agent("s1")).code == cmd::codes::invalid_args);
	const cmd::result limited = call("search.query", R"({"text":"rock","limit":2})", cmd::origin::agent("s1"));
	BOOST_REQUIRE(limited.ok);
	BOOST_TEST(limited.value.at("results").as_array().size() == 2u);
}

BOOST_FIXTURE_TEST_CASE(AnAgentsQuery_LeavesOffersForThePerson_ThePersonsOwnDoesNot, search_command_fixture)
{
	BOOST_TEST(call("search.query", R"({"text":"rock"})", cmd::origin::ui()).ok);
	BOOST_TEST(offers.all().empty());
	BOOST_TEST(call("search.query", R"({"text":"rock"})", cmd::origin::agent("s1")).ok);
	BOOST_TEST_REQUIRE(offers.all().size() == 2u);
	for (const edt::search_offers::offer& offer : offers.all()) BOOST_TEST(offer.session == "s1");
	BOOST_TEST(call("search.query", R"({"text":"nothing at all"})", cmd::origin::agent("s2")).ok);
	BOOST_TEST(offers.all().size() == 2u);
	offers.keep_sessions({ "s2" });
	BOOST_TEST(offers.all().empty());
}

BOOST_AUTO_TEST_CASE(TheOffers_KeepTheLastFiveOfASession)
{
	edt::search_offers offers;
	std::vector<edt::search_offers::offer> many;
	for (int i = 0; i < 9; ++i) many.push_back({ "s", "src", std::to_string(i), "t", "p" });
	offers.set("s", many);
	BOOST_TEST(offers.all().size() == edt::search_offers::k_max);
	offers.set("s", { many[0] });
	BOOST_TEST(offers.all().size() == 1u);
}

BOOST_FIXTURE_TEST_CASE(SearchReveal_AsksThePersonEachTime_AndOnlyShows, search_command_fixture)
{
	const cmd::command_desc* reveal = registry.find("search.reveal");
	BOOST_TEST_REQUIRE(reveal != nullptr);
	BOOST_TEST(reveal->risk == cmd::danger::confirm);
	BOOST_TEST(reveal->category == cmd::agent_category::read);
	BOOST_TEST(static_cast<bool>(reveal->describe));

	cmd::call asked;
	asked.args = json::parse(R"({"source":"Things","id":"res://rock.png"})");
	asked.from = cmd::origin::agent("s1");
	const std::optional<std::string> text = reveal->describe(asked);
	BOOST_TEST_REQUIRE(text.has_value());
	BOOST_TEST(text->find("rock") != std::string::npos);

	const cmd::result shown = call("search.reveal", R"({"source":"Things","id":"res://rock.png"})", cmd::origin::agent("s1"));
	BOOST_REQUIRE(shown.ok);
	BOOST_TEST(revealed == 1);
}

BOOST_FIXTURE_TEST_CASE(SearchReveal_GoesToAWindowAndFocusesIt, search_command_fixture)
{
	BOOST_REQUIRE(call("search.reveal", R"({"source":"Things","id":"p"})", cmd::origin::agent("s1")).ok);
	BOOST_TEST((focused == std::vector<std::string>{ "rock window" }));
}

BOOST_FIXTURE_TEST_CASE(SearchReveal_IsBusyWhileLocked_AndShowsNothing, search_command_fixture)
{
	lock = "Play is running";
	const cmd::result refused = call("search.reveal", R"({"source":"Things","id":"res://rock.png"})", cmd::origin::agent("s1"));
	BOOST_TEST(!refused.ok);
	BOOST_TEST(refused.code == cmd::codes::busy);
	BOOST_TEST(revealed == 0);
	BOOST_TEST(focused.empty());
	lock.clear();
	BOOST_TEST(call("search.reveal", R"({"source":"Things","id":"res://rock.png"})", cmd::origin::agent("s1")).ok);
}

BOOST_FIXTURE_TEST_CASE(SearchReveal_RefusesWhatIsGoneHasNothingToShowOrIsACommand, search_command_fixture)
{
	BOOST_TEST(call("search.reveal", R"({"source":"Things","id":"nope"})", cmd::origin::agent("s1")).code == cmd::codes::not_found);
	BOOST_TEST(call("search.reveal", R"({"source":"Nowhere","id":"p"})", cmd::origin::agent("s1")).code == cmd::codes::not_found);
	BOOST_TEST(call("search.reveal", R"({"source":"Things","id":"f"})", cmd::origin::agent("s1")).code == cmd::codes::disabled);
	BOOST_TEST(call("search.reveal", R"({"source":"Things","id":"c"})", cmd::origin::agent("s1")).code == cmd::codes::disabled);
	BOOST_TEST(call("search.reveal", R"({"id":"p"})", cmd::origin::agent("s1")).code == cmd::codes::invalid_args);
	reveal_works = false;
	BOOST_TEST(call("search.reveal", R"({"source":"Things","id":"res://rock.png"})", cmd::origin::agent("s1")).code == cmd::codes::failed);
	BOOST_TEST(ran.empty());
}

BOOST_AUTO_TEST_CASE(GoToResult_RunsACommandOnlyWhenItMay_AndFocusesWindowsAndSettings)
{
	std::vector<std::string> ran, focused;
	const edt::go_to_ports ports{ .run_command = [&ran](const std::string& id) { ran.push_back(id); return true; },
		.focus_window = [&focused](const std::string& title) { focused.push_back(title); } };
	edt::search_hit command;
	command.result.kind = edt::search_kind::command;
	command.result.command = "a.b";
	BOOST_TEST(edt::go_to_result(command, ports));
	BOOST_TEST((ran == std::vector<std::string>{ "a.b" }));
	BOOST_TEST(!edt::go_to_result(command, edt::go_to_ports{}));

	edt::search_hit setting;
	setting.result.kind = edt::search_kind::setting;
	setting.result.title = "Rounding";
	setting.result.path = { "Editor Settings", "Preset" };
	setting.result.reveal = [] { return true; };
	BOOST_TEST(edt::go_to_result(setting, ports));
	BOOST_TEST((focused == std::vector<std::string>{ "Editor Settings" }));

	edt::search_hit notice;
	notice.result.kind = edt::search_kind::notice;
	BOOST_TEST(!edt::has_go_to(notice));
}

BOOST_AUTO_TEST_SUITE_END()
