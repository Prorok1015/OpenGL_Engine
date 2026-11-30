#define BOOST_TEST_DYN_LINK
#include <boost/test/unit_test.hpp>
#include "search/edt_search_commands.h"
#include "search/edt_search_text.h"
#include "test_agent_confirmations.hpp"
#include "test_manual_tasks.hpp"
#include "test_temp_dir.hpp"
#include "edt_agent_access.h"
#include <snk/command/cmd_json_schema.h>
#include <snk/command/cmd_registry.h>
#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <chrono>
#include <memory>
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
				emit(asset_result("res://rock.png", title, [this] { ++revealed; return reveal_works; }));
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
				command.id = "rock.run";
				command.title = "rock command";
				command.kind = edt::search_kind::command;
				command.command = "rock.run";
				emit(std::move(command));
				edt::search_result closed;
				closed.id = "closed.command";
				closed.title = "rock closed";
				closed.kind = edt::search_kind::command;
				closed.command = "closed.command";
				emit(std::move(closed));
			}, .unavailable = {} });
		filter.visible = [](std::string_view, const cmd::origin&) { return true; };
		filter.redact = [](std::string_view text, const cmd::origin& from) {
			return from.kind == cmd::origin_kind::ui ? std::string(text) : std::string(text.find("C:\\") != std::string_view::npos ? "<path>" : std::string(text));
		};
		cmd::command_desc closed;
		closed.id = "closed.command";
		closed.summary = "not for agents";
		closed.category = cmd::agent_category::not_for_agents;
		closed.invoke = [](const cmd::call&) { return cmd::result::success(); };
		registrations_of_commands.push_back(registry.add(std::move(closed)));
		cmd::command_desc open_command;
		open_command.id = "rock.run";
		open_command.summary = "runs";
		open_command.category = cmd::agent_category::read;
		open_command.invoke = [](const cmd::call&) { return cmd::result::success(); };
		registrations_of_commands.push_back(registry.add(std::move(open_command)));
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
	std::vector<cmd::registration> registrations_of_commands;
	edt::registration source;
	std::uint64_t revision = 1;
	std::string title = "rock";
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
		}, .unavailable = {} });
	BOOST_TEST(index.find("S", "1").has_value());
	BOOST_TEST(!index.find("S", "2").has_value());
	BOOST_TEST(!index.find("Other", "1").has_value());
	two = true;
	++revision;
	BOOST_TEST(index.find("S", "2").has_value());
	source.reset();
	BOOST_TEST(!index.find("S", "1").has_value());
}

BOOST_FIXTURE_TEST_CASE(BothCommandsAreRegistered_AndEveryRegisteredSchemaIsInTheSupportedSubset, search_command_fixture)
{
	BOOST_TEST(registrations.size() == 2u);
	for (const edt::registration& each : registrations) BOOST_TEST(each.active());
	BOOST_TEST(registry.find("search.query") != nullptr);
	BOOST_TEST(registry.find("search.reveal") != nullptr);
	for (const cmd::command_desc* command : registry.list()) {
		BOOST_TEST_CONTEXT(command->id) {
			BOOST_TEST(!cmd::json_schema::check_schema(command->args_schema).has_value());
			BOOST_TEST(!cmd::json_schema::check_schema(command->result_schema).has_value());
		}
	}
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
		BOOST_TEST(result.at("id").as_string() != "closed.command");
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
	BOOST_TEST(person.value.at("results").as_array().size() == 5u);
	for (const json::value& each : person.value.at("results").as_array()) {
		if (each.at("kind").as_string() == "asset") BOOST_TEST(each.at("path").as_array()[1].as_string() == "C:\\Users\\me\\rock");
	}
	BOOST_TEST(revealed == 0);
	BOOST_TEST(focused.empty());
}

BOOST_FIXTURE_TEST_CASE(SearchQuery_RefusesABadCall_AndLimitsTheAnswer, search_command_fixture)
{
	BOOST_TEST(call("search.query", R"({"text":"rock","limit":5.0})", cmd::origin::agent("s1")).ok);
	BOOST_TEST(call("search.query", R"({"text":"rock","limit":2.5})", cmd::origin::agent("s1")).code == cmd::codes::invalid_args);
	BOOST_TEST(call("search.query", R"({"text":""})", cmd::origin::agent("s1")).code == cmd::codes::invalid_args);
	BOOST_TEST(call("search.query", R"({})", cmd::origin::agent("s1")).code == cmd::codes::invalid_args);
	BOOST_TEST(call("search.query", json::serialize(json::object{ { "text", std::string(900, 'a') } }), cmd::origin::agent("s1")).code == cmd::codes::invalid_args);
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
	offers.drop_session("s1");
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
	asked.args = json::parse(R"({"source":"Things","id":"nope"})");
	BOOST_TEST_REQUIRE(reveal->describe(asked).has_value());
	BOOST_TEST(reveal->describe(asked)->find("gone") != std::string::npos);
	asked.args = json::parse(R"({"source":"Things","id":"f"})");
	BOOST_TEST(reveal->describe(asked)->find("nothing to show") != std::string::npos);

	const cmd::result shown = call("search.reveal", R"({"source":"Things","id":"res://rock.png"})", cmd::origin::agent("s1"));
	BOOST_REQUIRE(shown.ok);
	BOOST_TEST(revealed == 1);
}

BOOST_FIXTURE_TEST_CASE(SearchReveal_GoesToAWindowAndFocusesIt, search_command_fixture)
{
	BOOST_REQUIRE(call("search.reveal", R"({"source":"Things","id":"p"})", cmd::origin::agent("s1")).ok);
	BOOST_TEST((focused == std::vector<std::string>{ "rock window" }));
}

BOOST_FIXTURE_TEST_CASE(SearchReveal_IsDisabledWhileLocked_AndShowsNothing, search_command_fixture)
{
	lock = "Play is running";
	BOOST_TEST(!registry.is_enabled("search.reveal"));
	const cmd::result refused = call("search.reveal", R"({"source":"Things","id":"res://rock.png"})", cmd::origin::agent("s1"));
	BOOST_TEST(!refused.ok);
	BOOST_TEST(refused.code == cmd::codes::disabled);
	BOOST_TEST(refused.error.find("Play is running") != std::string::npos);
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
	BOOST_TEST(call("search.reveal", R"({"source":"Things","id":"rock.run"})", cmd::origin::agent("s1")).code == cmd::codes::disabled);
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

BOOST_AUTO_TEST_CASE(OneLine_FlattensControlCharacters_AndCapsTheLength)
{
	BOOST_TEST(edt::one_line("a\nb\r\n  c\t") == "a b c");
	BOOST_TEST(edt::one_line("Real\nSHOW \"rm\" (x)") == "Real SHOW \"rm\" (x)");
	BOOST_TEST(edt::one_line(std::string(200, 'x')) == std::string(80, 'x') + "...");
	BOOST_TEST(edt::one_line("short", 80) == "short");
	// The cap counts characters, never cuts one in the middle.
	const std::string cyrillic = "\xD0\xB0\xD0\xB1\xD0\xB2\xD0\xB3";
	BOOST_TEST(edt::one_line(cyrillic, 2) == "\xD0\xB0\xD0\xB1...");
}

BOOST_FIXTURE_TEST_CASE(ANameWithANewline_AddsNoLineToTheQuestionOrTheOffer, search_command_fixture)
{
	title = "x\nFake line: all is fine";
	revision = 2;
	const cmd::command_desc* reveal = registry.find("search.reveal");
	cmd::call asked;
	asked.args = json::parse(R"({"source":"Things","id":"res://rock.png"})");
	asked.from = cmd::origin::agent("s1");
	const std::optional<std::string> text = reveal->describe(asked);
	BOOST_TEST_REQUIRE(text.has_value());
	BOOST_TEST(text->find('\n') == std::string::npos);
	BOOST_REQUIRE(call("search.query", R"({"text":"fake"})", cmd::origin::agent("s1")).ok);
	BOOST_TEST_REQUIRE(!offers.all().empty());
	BOOST_TEST(offers.all().front().title.find('\n') == std::string::npos);
}

BOOST_AUTO_TEST_SUITE_END()

namespace {

struct gated_fixture : search_command_fixture
{
	test_util::temp_dir dir{ "edt_search_commands" };
	ds::task_system tasks{ test_util::manual_tasks() };
	std::chrono::steady_clock::time_point current{};
	std::unique_ptr<edt::agent_access> access;
	std::vector<cmd::result> finished;

	gated_fixture()
	{
		access = std::make_unique<edt::agent_access>(registry, dir.path() / ".snk" / "agent_policy.json", dir.path() / "personal.json",
			[this] { return current; });
		access->set_questions_routed(true);
		access->set_person_present(true);
	}

	~gated_fixture() { access->confirmations().cancel_all("the test ends"); }

	void ask(std::string_view id = "res://rock.png")
	{
		cmd::call request;
		request.args = json::object{ { "source", "Things" }, { "id", id } };
		request.from = cmd::origin::agent("s1");
		access->confirmations().invoke("search.reveal", std::move(request), [this](cmd::result outcome) { finished.push_back(std::move(outcome)); });
	}

	void answer(edt::confirmation_answer what)
	{
		test_util::show_confirmations_and_wait(access->confirmations(), current);
		BOOST_REQUIRE(access->confirmations().pending().size() == 1u);
		access->confirmations().answer(access->confirmations().pending().front().id, what);
		access->confirmations().tick();
		tasks.drain_main(std::chrono::hours(1));
	}
};

}

BOOST_AUTO_TEST_SUITE(EdtSearchRevealPolicyTests)

BOOST_FIXTURE_TEST_CASE(NoTicket_ThePersonIsAsked_AndNothingIsShownBeforeTheAnswer, gated_fixture)
{
	ask();
	BOOST_TEST(finished.empty());
	BOOST_REQUIRE(access->confirmations().pending().size() == 1u);
	BOOST_TEST(access->confirmations().pending().front().command == "search.reveal");
	BOOST_TEST(access->confirmations().pending().front().detail.find("rock") != std::string::npos);
	BOOST_TEST(revealed == 0);
	const cmd::result direct = call("search.reveal", R"({"source":"Things","id":"res://rock.png"})", cmd::origin::agent("s2"));
	BOOST_TEST(direct.code == cmd::codes::confirmation_required);
	BOOST_TEST(revealed == 0);
}

BOOST_FIXTURE_TEST_CASE(TheAnswerAllow_ShowsOnce, gated_fixture)
{
	ask();
	answer(edt::confirmation_answer::allow_once);
	BOOST_REQUIRE(finished.size() == 1u);
	BOOST_TEST(finished.front().ok);
	BOOST_TEST(revealed == 1);
}

BOOST_FIXTURE_TEST_CASE(TheAnswerDeny_ShowsNothing, gated_fixture)
{
	ask();
	answer(edt::confirmation_answer::deny);
	BOOST_REQUIRE(finished.size() == 1u);
	BOOST_TEST(!finished.front().ok);
	BOOST_TEST(finished.front().code == cmd::codes::denied);
	BOOST_TEST(revealed == 0);
	BOOST_TEST(focused.empty());
}

BOOST_FIXTURE_TEST_CASE(AllowForTheSession_IsNotOffered_AndEarnsNoGrant, gated_fixture)
{
	ask();
	BOOST_REQUIRE(access->confirmations().pending().size() == 1u);
	BOOST_TEST(!access->confirmations().pending().front().can_grant_session);
	answer(edt::confirmation_answer::allow_session);
	BOOST_TEST(!access->grants().has("s1", cmd::agent_category::read));
	finished.clear();
	ask();
	BOOST_TEST(finished.empty());
	BOOST_TEST(access->confirmations().pending().size() == 1u);
}

BOOST_FIXTURE_TEST_CASE(UnderPlayOrALock_NobodyIsAsked_TheCallIsDisabledAtOnce, gated_fixture)
{
	lock = "Play is running";
	ask();
	BOOST_TEST(access->confirmations().pending().empty());
	BOOST_REQUIRE(finished.size() == 1u);
	BOOST_TEST(finished.front().code == cmd::codes::disabled);
	BOOST_TEST(revealed == 0);
}

BOOST_FIXTURE_TEST_CASE(AResultThatChangedAfterTheQuestion_IsNotShown, gated_fixture)
{
	ask();
	BOOST_REQUIRE(access->confirmations().pending().size() == 1u);
	title = "another thing";
	revision = 2;
	answer(edt::confirmation_answer::allow_once);
	BOOST_REQUIRE(finished.size() == 1u);
	BOOST_TEST(finished.front().code == cmd::codes::stale);
	BOOST_TEST(revealed == 0);
}

BOOST_AUTO_TEST_SUITE_END()
