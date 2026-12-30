#include <boost/test/unit_test.hpp>
#include "edt_play_input.h"
#include "edt_play_input_commands.h"
#include "edt_agent_policy.h"
#include <snk/command/cmd_types.h>
#include <snk/editor/edt_action_registry.h>
#include <snk/editor/edt_job_service.h>
#include <snk/input/inp_input_router.h>
#include <snk/input/inp_input_stack.h>
#include <boost/json/parse.hpp>
#include <chrono>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// #2252: the steps of play.input as frames of input, played into the set "play" alone and let go when anything takes over.

namespace {

constexpr auto k_left = static_cast<std::size_t>(core::inp::MOUSE_BUTTONS::LEFT);

struct input_fixture
{
	std::vector<edt::play_input_frame> frames_of(std::string_view steps, std::string* why = nullptr)
	{
		std::vector<edt::play_input_frame> out;
		const std::string refusal = edt::parse_play_input(boost::json::parse(steps).as_array(), { 100.f, 50.f }, out);
		if (why) *why = refusal;
		else BOOST_REQUIRE_EQUAL(refusal, "");
		return out;
	}

	struct result
	{
		bool finished = false;
		std::string stopped_by;
	};

	std::shared_ptr<result> start(std::string_view steps)
	{
		auto out = std::make_shared<result>();
		input.start({ .frames = frames_of(steps), .frame_size = { 100.f, 50.f }, .session = "agent", .wanted = [this] { return wanted; },
			.ended = [out](const std::string& stopped_by, std::size_t) {
				out->finished = true;
				out->stopped_by = stopped_by;
			} });
		return out;
	}

	inp::input_router router{ std::make_shared<inp::ecs_input_manager>() };
	std::optional<std::string> world = "main";
	bool person = false;
	bool wanted = true;
	std::chrono::steady_clock::time_point now{};
	edt::play_input input{ { .router = router,
		.target = [this] { return world; },
		.picture = [] { return std::optional{ glm::ivec2{ 200, 100 } }; },
		.person_acted = [this] { return std::exchange(person, false); },
		.now = [this] { return now; } } };
};

cmd::command_desc play_input_command()
{
	cmd::command_desc out;
	out.id = "play.input";
	out.category = cmd::agent_category::play;
	out.mutates = true;
	return out;
}

cmd::policy_mode mode_of(const edt::policy_layer& project, const edt::policy_layer& personal, bool flag)
{
	const cmd::command_desc command = play_input_command();
	return edt::effective_mode_of_call(command, command.category, project, personal, {}, {}, false, flag).mode;
}

}

BOOST_FIXTURE_TEST_SUITE(EdtPlayInput, input_fixture)

BOOST_AUTO_TEST_CASE(AClickIsThePointerThereThenDownThenUp)
{
	const auto frames = frames_of(R"([{"type":"click","x":10,"y":20}])");

	BOOST_REQUIRE_EQUAL(frames.size(), 3u);
	BOOST_TEST(!frames[0].mouse[k_left]);
	BOOST_TEST(frames[1].mouse[k_left]);
	BOOST_TEST(!frames[2].mouse[k_left]);
	BOOST_TEST(frames[1].at.x == 10.f);
}

BOOST_AUTO_TEST_CASE(ADragHoldsTheButtonAllTheWay)
{
	const auto frames = frames_of(R"([{"type":"drag","x":0,"y":0,"to_x":80,"to_y":40}])");

	BOOST_TEST(frames[frames.size() - 2].mouse[k_left]);
	BOOST_TEST(frames[frames.size() - 2].at.x == 80.f);
	BOOST_TEST(!frames.back().mouse[k_left]);
}

BOOST_AUTO_TEST_CASE(BadStepsAreRefusedByTheirNumber)
{
	for (const char* steps : { R"([{"type":"move","x":100,"y":0}])", R"([{"type":"key","key":"no such key"}])", R"([{"type":"wait","ms":10000}])" }) {
		std::string why;
		frames_of(steps, &why);
		BOOST_TEST(!why.empty(), steps);
	}
}

BOOST_AUTO_TEST_CASE(TheFramesDriveThePlaySetAlone_InPixelsOfItsPicture)
{
	const auto outcome = start(R"([{"type":"down","x":10,"y":20}])");

	BOOST_TEST(input.tick());
	BOOST_TEST(router.driven("play"));
	BOOST_TEST(!router.driven("level"));
	BOOST_TEST(router.raw_state("play").mouse_pos.x == 20.f);
	BOOST_TEST(router.route("play", "main").state.mouse_pos.y == 40.f);
	BOOST_TEST(router.raw_state().mouse_pos.x == 0.f);

	BOOST_TEST(input.tick());
	BOOST_TEST(router.raw_state("play").mouse[k_left]);
	BOOST_TEST(!input.tick());
	BOOST_TEST(!router.driven("play"));
	BOOST_TEST(outcome->finished);
	BOOST_TEST(outcome->stopped_by.empty());
	BOOST_TEST(input.shown());
	now += edt::play_input::k_shown_after;
	BOOST_TEST(!input.shown());
}

BOOST_AUTO_TEST_CASE(ThePersonTheEndOfPlayOrACancelLetsGoAtOnce_AndAfterThePersonNothingStarts)
{
	for (const int by : { 0, 1, 2 }) {
		world = "main";
		wanted = true;
		input.on_play_changed(edt::play_state::stopped, edt::play_reason::agent);
		input.on_play_changed(edt::play_state::playing, edt::play_reason::user);
		const auto outcome = start(R"([{"type":"down","x":1,"y":1},{"type":"wait","ms":1000}])");
		input.tick();
		if (by == 0) person = true;
		if (by == 1) world.reset();
		if (by == 2) wanted = false;

		BOOST_TEST(!input.tick());
		BOOST_TEST(!router.driven("play"));
		BOOST_TEST(!outcome->stopped_by.empty());
		BOOST_TEST(input.refused() == (by == 0));
	}
}

BOOST_AUTO_TEST_CASE(WhatThePersonDoesBetweenCallsRefusesTheNext_UntilTheyStartPlayAgain)
{
	using edt::play_reason;
	using edt::play_state;
	const auto run = [&] {
		start(R"([{"type":"move","x":1,"y":1}])");
		while (input.tick()) {}
	};
	const auto person_plays = [&] {
		input.on_play_changed(play_state::stopped, play_reason::user);
		input.on_play_changed(play_state::playing, play_reason::user);
	};
	person = true;
	BOOST_TEST(!input.refused());
	person_plays();

	run();
	person = true;
	BOOST_TEST(input.refused());

	person_plays();
	BOOST_TEST(!input.refused());
	run();
	input.on_play_changed(play_state::stopped, play_reason::user);
	input.on_play_changed(play_state::playing, play_reason::agent);
	BOOST_TEST(input.refused());

	person_plays();
	run();
	input.on_play_changed(play_state::paused, play_reason::user);
	input.on_play_changed(play_state::playing, play_reason::user);
	BOOST_TEST(input.refused());

	// A module reload stops and starts Play by itself: what the person said stays.
	input.on_play_changed(play_state::stopped, play_reason::stopped_for_reload);
	input.on_play_changed(play_state::playing, play_reason::module_reloaded);
	BOOST_TEST(input.refused());
}

BOOST_AUTO_TEST_CASE(TheClosedSessionOfTheCallerLetsGo_AndATornDownEditorTellsNobody)
{
	const auto first = start(R"([{"type":"down","x":1,"y":1},{"type":"wait","ms":1000}])");
	input.tick();
	input.on_session_closed("another");
	BOOST_TEST(input.running());
	input.on_session_closed("agent");
	BOOST_TEST(!router.driven("play"));
	BOOST_TEST(first->finished);

	const auto second = start(R"([{"type":"down","x":1,"y":1}])");
	input.tick();
	input.abandon();
	BOOST_TEST(!router.driven("play"));
	BOOST_TEST(!second->finished);
}

BOOST_AUTO_TEST_CASE(TheProjectAndACategoryOpenNothing_ThePersonsWordDoes_AndTheirDenyWins)
{
	edt::policy_layer none;
	edt::policy_layer project_allows;
	project_allows.commands["play.input"] = cmd::policy_mode::allow;
	project_allows.categories[cmd::agent_category::play] = cmd::policy_mode::allow;
	edt::policy_layer person_allows;
	person_allows.commands["play.input"] = cmd::policy_mode::allow;
	edt::policy_layer person_denies;
	person_denies.commands["play.input"] = cmd::policy_mode::deny;
	edt::policy_layer person_category;
	person_category.categories[cmd::agent_category::play] = cmd::policy_mode::allow;

	BOOST_CHECK(mode_of(none, none, false) == cmd::policy_mode::deny);
	BOOST_CHECK(mode_of(project_allows, none, false) == cmd::policy_mode::deny);
	BOOST_CHECK(mode_of(none, person_category, false) == cmd::policy_mode::deny);
	BOOST_CHECK(mode_of(none, person_allows, false) == cmd::policy_mode::allow);
	BOOST_CHECK(mode_of(none, none, true) == cmd::policy_mode::allow);
	BOOST_CHECK(mode_of(none, person_denies, true) == cmd::policy_mode::deny);
	BOOST_CHECK(mode_of(person_denies, person_allows, true) == cmd::policy_mode::deny);
}

BOOST_AUTO_TEST_CASE(TheCommand_RefusesWithoutTrustOrPlay_ASecondCall_AndAfterThePerson_AndACancelLetsGo)
{
	ds::task_system_config config;
	config.mode = ds::policy::manual;
	ds::task_system tasks(config);
	edt::job_service jobs(tasks);
	edt::action_registry actions;
	std::optional<std::string> refusal = "the project is not trusted";
	int followed = 0;
	const edt::registration command = edt::register_play_input_command(actions,
		{ .input = input, .jobs = jobs, .refusal = [&] { return refusal; }, .follow = [&] { ++followed; } });
	const auto call = [&](std::string_view session) {
		return actions.invoke("play.input", { { "width", 100 }, { "height", 50 },
			{ "steps", boost::json::parse(R"([{"type":"down","x":1,"y":1},{"type":"wait","ms":1000}])") } },
			cmd::origin::agent(std::string(session)));
	};

	BOOST_TEST(call("s1").code == std::string(cmd::codes::denied));
	BOOST_TEST(!input.running());
	refusal.reset();

	const edt::action_result first = call("s1");
	BOOST_REQUIRE_MESSAGE(first.ok, first.error);
	input.tick();
	BOOST_TEST(call("s2").code == std::string(cmd::codes::failed));
	const auto job = first.value.as_object().at("job").to_number<std::uint64_t>();
	// A JavaScript client reads it as a double.
	BOOST_TEST(job < (std::uint64_t{ 1 } << 53));
	BOOST_TEST(jobs.cancel(job));
	BOOST_TEST(!input.tick());
	BOOST_TEST(!router.driven("play"));

	const edt::action_result second = call("s2");
	BOOST_REQUIRE_MESSAGE(second.ok, second.error);
	person = true;
	input.tick();
	BOOST_TEST(call("s1").code == std::string(cmd::codes::denied));
	const auto done = jobs.info(second.value.as_object().at("job").to_number<std::uint64_t>());
	BOOST_REQUIRE(done.has_value());
	BOOST_TEST((done->status == edt::job_status::done));
	BOOST_TEST(!done->result->as_object().at("completed").as_bool());
	BOOST_TEST(followed == 2);
}

BOOST_AUTO_TEST_SUITE_END()
