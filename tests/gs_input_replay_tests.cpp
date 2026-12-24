#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include <snk/ecs/ecs_random.hpp>
#include <snk/ecs/ecs_system.h>
#include <snk/game/gs_input_replay.h>
#include <snk/game/gs_input_routing.h>
#include <snk/input/inp_action_state.h>
#include <snk/input/inp_ecs_input_manager.h>
#include <snk/input/inp_input_router.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_scene_switch.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_component_schema.h>
#include <snk/scene/scn_time.h>
#include <boost/describe.hpp>
#include <boost/json/parse.hpp>
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Recording and replaying the input of a run (#567). A game runs in one host with live input, and its recording in another
// that gets none: what the second ends with is what the first did.

namespace replay_test
{
	// Moved by the keys, the mouse, the actions, the time and the random stream of its world.
	struct walker
	{
		float x = 0.f;
		float y = 0.f;
		int jumps = 0;
		int clicks = 0;
		int luck = 0;
	};
	BOOST_DESCRIBE_STRUCT(walker, (), (x, y, jumps, clicks, luck))
}

namespace {

using core::inp::KEY_ACTION;
using KB = core::inp::KEYBOARD_BUTTONS;
using MB = core::inp::MOUSE_BUTTONS;
using replay_test::walker;

struct editor_mark {};

constexpr auto idx(KB key) { return static_cast<std::size_t>(key); }

const glm::ivec4 k_view{ 0, 0, 399, 200 };

constexpr const char* k_first_level = R"({"__type":"level_desc","name":"first","worlds":[
	{"__type":"world_desc","name":"table","systems":["inp::update_input_state","inp::update_actions","test::walk"]}]})";
constexpr const char* k_second_level = R"({"__type":"level_desc","name":"second","worlds":[
	{"__type":"world_desc","name":"cellar","systems":["inp::update_input_state","inp::update_actions","test::walk"]}]})";

void walk(entt::registry& reg)
{
	auto& ctx = reg.ctx();
	if (reg.view<walker>().empty()) reg.emplace<walker>(reg.create());
	auto& me = reg.get<walker>(reg.view<walker>().front());
	const auto& input = ctx.get<inp::input_state>();
	const float dt = ctx.get<scn::delta_time>().dt;
	if (input.keyboard[idx(KB::D)]) me.x += 3.f * dt;
	me.y += input.mouse_dir.y + input.scroll.y * dt;
	if (input.mouse[static_cast<std::size_t>(MB::LEFT)]) {
		++me.clicks;
		me.luck += ctx.get<ecs::rng>().next_int(1, 6);
	}
	const auto* actions = ctx.find<inp::action_state>();
	if (actions && actions->pressed("Jump")) ++me.jumps;
	if (actions && actions->pressed("Leave")) scn::request_level(reg, test_util::ram_res_env::tag_of("second.desc"));
}

std::shared_ptr<const inp::action_map> bindings()
{
	auto map = std::make_shared<inp::action_map>();
	map->add("Jump", { KB::SPACE });
	map->add("Leave", { KB::L });
	return map;
}

struct host : test_util::scene_env
{
	host()
		: source(std::make_shared<inp::ecs_input_manager>())
		, router(source)
		, mgr(*rs, *assembler, sf, std::make_shared<scn::hot_reload_manager>(*assembler, *rs))
	{
		inp::register_ecs_input_system(sf, source);
		sf.register_system<&walk>("test::walk", { .phase = ecs::phase::update });
		mgr.add_event<inp::action_event>();
		mgr.catalog().add<walker>("test.walker", desc::bind_described<walker>("test.walker", 1, desc::schema_kind::component));
		put("second.desc", k_second_level);
		BOOST_REQUIRE(mgr.load_level(put("first.desc", k_first_level)));
		pump();
		mgr.level_set().set_mode(ecs::run_mode::play);
		mgr.level_set().set_seed(77);
	}

	template<class Payload>
	void send(Payload payload)
	{
		inp::input_event event;
		event.construct_payload<Payload>(payload);
		source->on_handle_event(nullptr, event);
	}
	void key(KB key, bool down) { send(core::inp::keyboard_event{ key, down ? KEY_ACTION::DOWN : KEY_ACTION::UP }); }
	void button(bool down) { send(core::inp::mouse_click_event{ MB::LEFT, down ? KEY_ACTION::DOWN : KEY_ACTION::UP }); }
	void cursor(glm::vec2 at) { send(core::inp::cursor_move_event{ at }); }
	void wheel(float notches) { send(core::inp::scroll_move_event{ glm::vec2{ 0.f, notches } }); }

	// As the update stage does it, the view bound by a panel.
	void frame(float dt, gs::input_tape* tape = nullptr)
	{
		router.bind_game_view({ .set = "level" }, k_view);
		gs::tape_frame now{ std::chrono::duration<float>(dt), actions, { 800, 400 } };
		if (tape) tape->begin_frame(now);
		gs::route_input(router, mgr, now.actions, { .window_size = now.window });
		router.clear_bindings();
		mgr.update(now.dt);
		if (after_worlds) after_worlds();
		if (tape) tape->end_frame();
		source->reset_frame_deltas();
	}

	walker walker_of(std::string_view world)
	{
		auto& reg = mgr.get_set("level").get(world).state();
		return reg.get<walker>(reg.view<walker>().front());
	}

	std::function<std::size_t()> loads() { return [this] { return rs->pending_loads(); }; }

	std::shared_ptr<inp::ecs_input_manager> source;
	inp::input_router router;
	ecs::system_factory sf;
	scn::context_manager mgr;
	std::shared_ptr<const inp::action_map> actions = bindings();
	// Still inside the update of the worlds for a tape, as what context_manager::update calls after a set.
	std::function<void()> after_worlds;
};

// A camera of the first world, as a panel of the editor sizes it.
glm::ivec2& add_camera(host& game)
{
	auto& reg = game.mgr.get_set("level").get("table").state();
	return reg.emplace<scn::camera_component>(reg.create()).m_viewport.size;
}

gs::recording_writer::sink into(std::string& text)
{
	return [&text](std::string_view lines) {
		text += lines;
		return std::string{};
	};
}

std::unique_ptr<gs::input_recorder> recorder_of(host& game, std::string& text, std::uint32_t check_every = 10)
{
	return std::make_unique<gs::input_recorder>(game.mgr, game.router,
		gs::input_recorder::options{ .set = "level", .header = {}, .check_every = check_every, .unfinished = game.loads() }, into(text));
}

std::shared_ptr<const gs::recording> read(std::string_view text)
{
	std::string error;
	auto out = gs::recording::read(text, error);
	BOOST_REQUIRE_MESSAGE(out, error);
	return out;
}

std::string refusal(std::string_view text)
{
	std::string error;
	BOOST_TEST(!gs::recording::read(text, error));
	return error;
}

// Thirty frames of uneven length with something of everything.
void play_a_game(host& game, gs::input_recorder& tape)
{
	for (int i = 0; i < 30; ++i) {
		if (i == 2) game.cursor({ 100, 50 });
		if (i == 3) game.key(KB::D, true);
		if (i == 9) game.key(KB::D, false);
		if (i == 5) game.key(KB::SPACE, true);
		if (i == 7) game.key(KB::SPACE, false);
		if (i >= 10 && i < 14) game.cursor({ 100 + i, 50 + 3 * i });
		if (i == 12) game.wheel(2.f);
		if (i == 15) game.button(true);
		if (i == 18) game.button(false);
		if (i == 20) game.router.inject({ "level", "table" }, "Jump", inp::action_edge::pressed);
		if (i == 21) game.router.inject({ "level", "table" }, "Jump", inp::action_edge::released);
		if (i == 22) game.mgr.level_set().set_time_scale(0.5f);
		if (i == 24) game.mgr.level_set().set_mode(ecs::run_mode::pause);
		if (i == 26) game.mgr.level_set().step(1);
		if (i == 28) game.mgr.level_set().set_mode(ecs::run_mode::play);
		game.frame(0.011f + 0.0013f * static_cast<float>(i % 7), &tape);
		game.pump();
	}
	tape.finish("stopped");
}

gs::replay_report replay(host& game, std::shared_ptr<const gs::recording> recording)
{
	gs::input_replayer tape(game.mgr, game.router, std::move(recording), { .set = "level", .unfinished = game.loads() });
	for (int i = 0; i < 1000 && tape.report().status == gs::replay_status::running; ++i) {
		game.frame(0.25f, &tape);
		game.pump();
	}
	return tape.report();
}

}

BOOST_TEST_DONT_PRINT_LOG_VALUE(gs::replay_status)

BOOST_AUTO_TEST_SUITE(InputReplayTests)

BOOST_AUTO_TEST_CASE(AReplayWithoutLiveInput_EndsWhereTheRecordedRunDid)
{
	std::string text;
	host first;
	play_a_game(first, *recorder_of(first, text));
	const walker recorded = first.walker_of("table");
	BOOST_TEST(recorded.x > 0.f);
	BOOST_TEST(recorded.y != 0.f);
	BOOST_TEST(recorded.jumps == 2);
	BOOST_TEST(recorded.clicks == 3);

	host second;
	const gs::replay_report report = replay(second, read(text));
	BOOST_TEST((report.status == gs::replay_status::matched), report.message);
	BOOST_TEST(report.frames == 30u);
	BOOST_TEST(report.checks == 3u);
	const walker replayed = second.walker_of("table");
	BOOST_TEST(replayed.x == recorded.x);
	BOOST_TEST(replayed.y == recorded.y);
	BOOST_TEST(replayed.jumps == recorded.jumps);
	BOOST_TEST(replayed.clicks == recorded.clicks);
	BOOST_TEST(replayed.luck == recorded.luck);
	BOOST_TEST((second.mgr.level_set().mode() == ecs::run_mode::pause));
}

BOOST_AUTO_TEST_CASE(LiveInputDuringAReplay_DoesNotReachTheGame)
{
	std::string text;
	host first;
	play_a_game(first, *recorder_of(first, text));

	host second;
	second.cursor({ 20, 20 });
	second.key(KB::D, true);
	second.button(true);
	second.router.inject({ "level", "table" }, "Jump", inp::action_edge::pressed);
	const gs::replay_report report = replay(second, read(text));
	BOOST_TEST((report.status == gs::replay_status::matched), report.message);
}

BOOST_AUTO_TEST_CASE(ThePanelsOfAnotherSize_DoNotReachTheReplay)
{
	std::string text;
	host first;
	glm::ivec2& recorded = add_camera(first);
	{
		auto tape = recorder_of(first, text, 1);
		for (int i = 0; i < 6; ++i) {
			first.frame(0.01f, tape.get());
			recorded = i < 3 ? glm::ivec2{ 640, 360 } : glm::ivec2{ 800, 450 };
		}
		tape->finish("done");
	}

	host second;
	glm::ivec2& here = add_camera(second);
	gs::input_replayer tape(second.mgr, second.router, read(text), { .set = "level" });
	std::vector<glm::ivec2> seen;
	second.after_worlds = [&] { seen.push_back(here); };
	for (int i = 0; i < 6; ++i) {
		second.frame(0.01f, &tape);
		here = { 100, 50 };
	}
	BOOST_TEST((tape.report().status == gs::replay_status::matched), tape.report().message);
	BOOST_TEST((seen == std::vector<glm::ivec2>{ { 0, 0 }, { 640, 360 }, { 640, 360 }, { 640, 360 }, { 800, 450 }, { 800, 450 } }));
}

BOOST_AUTO_TEST_CASE(APauseOfTheHostInsideTheUpdate_IsInTheFile_OneOfTheGameIsNot)
{
	const auto record = [](bool of_the_host) {
		std::string text;
		host game;
		auto tape = recorder_of(game, text, 2);
		int frame = 0;
		game.after_worlds = [&] {
			if (frame++ != 2) return;
			game.mgr.level_set().set_mode(ecs::run_mode::pause);
			if (of_the_host) tape->run_state_set_outside();
		};
		for (int i = 0; i < 6; ++i) game.frame(0.01f, tape.get());
		tape->finish("done");
		return text;
	};
	const auto replayed = [](std::string_view text, bool game_pauses) {
		host game;
		gs::input_replayer tape(game.mgr, game.router, read(text), { .set = "level" });
		int frame = 0;
		if (game_pauses) {
			game.after_worlds = [&] { if (frame++ == 2) game.mgr.level_set().set_mode(ecs::run_mode::pause); };
		}
		for (int i = 0; i < 6; ++i) game.frame(0.01f, &tape);
		return tape.report().status;
	};
	const std::string by_the_host = record(true);
	const std::string by_the_game = record(false);
	BOOST_TEST(by_the_host.find("\"mode\":\"pause\"") != std::string::npos);
	BOOST_TEST(by_the_game.find("\"mode\":\"pause\"") == std::string::npos);
	BOOST_TEST((replayed(by_the_host, false) == gs::replay_status::matched));
	BOOST_TEST((replayed(by_the_game, true) == gs::replay_status::matched));
	BOOST_TEST((replayed(by_the_game, false) == gs::replay_status::diverged));
}

BOOST_AUTO_TEST_CASE(APauseDuringAReplay_DoesNotStopIt)
{
	std::string text;
	host first;
	play_a_game(first, *recorder_of(first, text));
	host second;
	gs::input_replayer tape(second.mgr, second.router, read(text), { .set = "level", .unfinished = second.loads() });
	for (int i = 0; i < 30; ++i) {
		second.frame(0.01f, &tape);
		if (i == 5) second.mgr.level_set().set_mode(ecs::run_mode::pause);
		if (i == 7) second.mgr.level_set().set_time_scale(3.f);
	}
	BOOST_TEST((tape.report().status == gs::replay_status::matched), tape.report().message);
}

BOOST_AUTO_TEST_CASE(ARecording_BeginsOnceNothingIsLoading)
{
	std::string text;
	host game;
	std::size_t loading = 2;
	std::chrono::steady_clock::time_point now{};
	const auto tape_of = [&] {
		return std::make_unique<gs::input_recorder>(game.mgr, game.router, gs::input_recorder::options{ .set = "level", .header = {},
			.unfinished = [&loading] { return loading; }, .patience = std::chrono::seconds{ 5 }, .clock = [&now] { return now; } }, into(text));
	};
	auto tape = tape_of();
	game.frame(0.01f, tape.get());
	BOOST_TEST(tape->frames() == 0u);
	BOOST_TEST(game.mgr.level_set().frames_run() == 0u);
	BOOST_TEST(game.mgr.level_set().active());
	loading = 0;
	game.frame(0.01f, tape.get());
	BOOST_TEST(tape->frames() == 1u);
	tape->finish("done");

	loading = 1;
	tape = tape_of();
	game.frame(0.01f, tape.get());
	now += std::chrono::seconds{ 6 };
	game.frame(0.01f, tape.get());
	BOOST_TEST(tape->frames() == 1u);
}

BOOST_AUTO_TEST_CASE(ACameraOfTheEditorInTheWorlds_IsNotRecorded_AndOneThatComesLaterIsMarked)
{
	std::string text;
	host game;
	game.mgr.catalog().add_editor_only<editor_mark>("test.editor_mark");
	const auto put_camera = [&game] {
		auto& reg = game.mgr.get_set("level").get("table").state();
		const entt::entity camera = reg.create();
		reg.emplace<editor_mark>(camera);
		reg.emplace<scn::camera_component>(camera).m_viewport.size = { 300, 200 };
	};
	put_camera();
	auto tape = recorder_of(game, text);
	game.frame(0.01f, tape.get());
	game.frame(0.01f, tape.get());
	BOOST_TEST(text.find("\"mark\"") == std::string::npos);
	put_camera();
	game.frame(0.01f, tape.get());
	tape->finish("done");
	BOOST_TEST(text.find("\"views\"") == std::string::npos);
	const auto recording = read(text);
	BOOST_REQUIRE(recording->marks().size() == 1u);
	BOOST_TEST(recording->marks().front().frame == 2u);
}

BOOST_AUTO_TEST_CASE(TheHostOfAReplay_SetsHowTheWorldsRun)
{
	std::string text;
	host first;
	play_a_game(first, *recorder_of(first, text));
	host second;
	std::vector<ecs::run_mode> modes;
	gs::input_replayer tape(second.mgr, second.router, read(text), { .set = "level", .unfinished = second.loads(),
		.set_run = [&modes](scn::context_set& set, const gs::run_state& run) {
			modes.push_back(run.mode);
			set.set_time_scale(run.time_scale);
			if (run.mode == ecs::run_mode::step) set.step(run.steps);
			else set.set_mode(run.mode);
		} });
	for (int i = 0; i < 30; ++i) second.frame(0.01f, &tape);
	BOOST_TEST((tape.report().status == gs::replay_status::matched), tape.report().message);
	using ecs::run_mode;
	// The last one is the end of the replay.
	BOOST_TEST((modes == std::vector<run_mode>{ run_mode::play, run_mode::play, run_mode::pause, run_mode::step, run_mode::play, run_mode::pause }));
}

BOOST_AUTO_TEST_CASE(AnEditByHand_IsMarkedOnce_AndNamedWhenTheReplayParts)
{
	std::string text;
	host first;
	auto recording_tape = recorder_of(first, text, 2);
	for (int i = 0; i < 6; ++i) {
		first.frame(0.01f, recording_tape.get());
		if (i < 2) continue;
		auto& reg = first.mgr.get_set("level").get("table").state();
		reg.get<walker>(reg.view<walker>().front()).luck = 100 + i;
		recording_tape->mark("an edit in the inspector");
	}
	recording_tape->finish("done");
	const auto recording = read(text);
	BOOST_REQUIRE(recording->marks().size() == 1u);
	BOOST_TEST(recording->marks().front().frame == 3u);

	host second;
	const gs::replay_report report = replay(second, recording);
	BOOST_TEST((report.status == gs::replay_status::diverged));
	BOOST_TEST(report.frames == 4u);
	BOOST_TEST(report.message.find("before frame 3 ") != std::string::npos, report.message);
	BOOST_TEST(report.message.find("an edit in the inspector") != std::string::npos, report.message);
}

BOOST_AUTO_TEST_CASE(AnotherInput_IsFoundAtTheNextCheck_WithTheWorldAndTheComponent)
{
	std::string text;
	host first;
	play_a_game(first, *recorder_of(first, text));
	// The click is taken out.
	const std::size_t line = text.find("\"buttons\":[0]");
	BOOST_REQUIRE(line != std::string::npos);
	text.replace(line, std::string_view{ "\"buttons\":[0]" }.size(), "\"buttons\":[ ]");

	host second;
	const gs::replay_report report = replay(second, read(text));
	BOOST_TEST((report.status == gs::replay_status::diverged));
	BOOST_TEST(report.frames == 20u);
	BOOST_REQUIRE(report.difference.has_value());
	BOOST_TEST(report.difference->world == "table");
	BOOST_TEST(report.message.find("after frame 19") != std::string::npos, report.message);
}

BOOST_AUTO_TEST_CASE(KeysTypedOutsideTheGame_AreNotInTheFile)
{
	std::string text;
	host game;
	{
		auto tape = recorder_of(game, text);
		game.cursor({ 700, 50 });
		game.key(KB::P, true);
		game.frame(0.01f, tape.get());
		game.key(KB::P, false);
		game.frame(0.01f, tape.get());
	}
	BOOST_TEST(text.find("\"keys\"") == std::string::npos);
}

BOOST_AUTO_TEST_CASE(AKeyHeldWhileTheCursorComesIn_IsUpUntilItIsPressedAgain_ForTheRunAsForTheReplay)
{
	std::string text;
	host first;
	{
		auto tape = recorder_of(first, text, 2);
		first.cursor({ 700, 50 });
		first.key(KB::D, true);
		first.frame(0.01f, tape.get());
		first.cursor({ 100, 50 });
		first.frame(0.01f, tape.get());
		BOOST_TEST(first.walker_of("table").x == 0.f);
		first.key(KB::D, false);
		first.frame(0.01f, tape.get());
		first.key(KB::D, true);
		first.frame(0.01f, tape.get());
		BOOST_TEST(first.walker_of("table").x > 0.f);
		tape->finish("done");
	}
	host second;
	BOOST_TEST((replay(second, read(text)).status == gs::replay_status::matched));
}

BOOST_AUTO_TEST_CASE(ALevelSwitch_HappensInTheRecordedFrame_WhetherTheLevelLoadsSoonerOrLater)
{
	const auto run = [](host& game, gs::input_tape& tape, int frames, int pump_from) {
		for (int i = 0; i < frames; ++i) {
			game.frame(0.01f, &tape);
			if (i >= pump_from) game.pump();
		}
	};
	const auto record = [&run](std::string& text, int pump_from) {
		host game;
		auto tape = recorder_of(game, text, 4);
		game.cursor({ 100, 50 });
		game.frame(0.01f, tape.get());
		game.key(KB::L, true);
		run(game, *tape, 12, pump_from);
		BOOST_TEST(game.mgr.level_set().has("cellar"));
		tape->finish("done");
	};

	for (const auto& [recorded_from, replayed_from] : { std::pair{ 0, 6 }, std::pair{ 6, 0 } }) {
		BOOST_TEST_CONTEXT("recorded: loads from frame " << recorded_from << ", replayed: from frame " << replayed_from) {
			std::string text;
			record(text, recorded_from);
			host game;
			gs::input_replayer tape(game.mgr, game.router, read(text), { .set = "level", .unfinished = game.loads() });
			run(game, tape, 40, replayed_from);
			BOOST_TEST((tape.report().status == gs::replay_status::matched), tape.report().message);
			BOOST_TEST(game.mgr.level_set().has("cellar"));
		}
	}
}

BOOST_AUTO_TEST_CASE(WorkThatIsLateInTheReplay_HoldsTheWorlds_AndGivesUpAfterThePatience)
{
	std::string text;
	host first;
	play_a_game(first, *recorder_of(first, text));

	host second;
	std::size_t unfinished = 0;
	std::chrono::steady_clock::time_point now{};
	gs::input_replayer tape(second.mgr, second.router, read(text),
		{ .set = "level", .unfinished = [&unfinished] { return unfinished; }, .patience = std::chrono::seconds{ 5 }, .clock = [&now] { return now; } });
	second.frame(0.01f, &tape);
	BOOST_TEST(tape.report().frames == 1u);
	const auto frames_run = second.mgr.level_set().frames_run();

	unfinished = 1;
	second.frame(0.01f, &tape);
	now += std::chrono::seconds{ 4 };
	second.frame(0.01f, &tape);
	BOOST_TEST(tape.report().frames == 1u);
	BOOST_TEST(second.mgr.level_set().frames_run() == frames_run);
	BOOST_TEST(second.mgr.level_set().active());

	unfinished = 0;
	second.frame(0.01f, &tape);
	BOOST_TEST(tape.report().frames == 2u);

	unfinished = 3;
	second.frame(0.01f, &tape);
	now += std::chrono::seconds{ 6 };
	second.frame(0.01f, &tape);
	BOOST_TEST((tape.report().status == gs::replay_status::stuck));
	BOOST_TEST(tape.report().message.find("3 load(s)") != std::string::npos, tape.report().message);
	BOOST_TEST(second.mgr.level_set().active());
}

BOOST_AUTO_TEST_CASE(AFileWhoseWriterDied_IsGoodUpToItsLastWholeLine)
{
	std::string text;
	host first;
	play_a_game(first, *recorder_of(first, text));
	const std::size_t second_check = text.find("{\"check\":19");
	BOOST_REQUIRE(second_check != std::string::npos);
	const std::string cut = text.substr(0, text.find('\n', second_check) + 10);

	const auto recording = read(cut);
	BOOST_TEST(recording->cut_off());
	BOOST_TEST(recording->end_reason().empty());
	BOOST_TEST(recording->frames() == 20u);
	host second;
	BOOST_TEST((replay(second, recording).status == gs::replay_status::matched));
}

BOOST_AUTO_TEST_CASE(WhatIsNoRecording_IsRefusedWithTheLine)
{
	const std::string header = R"({"format":"snk.input_recording","version":1})" "\n";
	BOOST_TEST(refusal("") == "it has no header");
	BOOST_TEST(refusal(header) == "it has no frames");
	BOOST_TEST(refusal("{\"format\":\"other\"}\n") == "it is no input recording");
	BOOST_TEST(refusal("{\"format\":\"snk.input_recording\",\"version\":2}\n").find("newer engine") != std::string::npos);
	for (const char* line : { "[]", "{", "{}", R"({"f":1,"dt":0.1})", R"({"f":0,"dt":-1})", R"({"f":0,"dt":"x"})", R"({"dt":[0.1,-2]})",
			 R"({"f":0,"dt":0.1,"keys":[100000]})", R"({"f":0,"dt":0.1,"buttons":[-100000]})", R"({"f":0,"dt":0.1,"at":[1]})",
			 R"({"f":0,"dt":0.1,"feed":{"from":"elsewhere"}})", R"({"f":0,"dt":0.1,"run":{"mode":"fly"}})",
			 R"({"f":0,"dt":0.1,"views":[1]})", R"({"f":0,"dt":0.1,"views":[{"rect":[0,0,100000,1]}]})", R"({"mark":3,"text":"a"})", R"({"check":0,"worlds":{}})" }) {
		BOOST_TEST_CONTEXT(line) {
			BOOST_TEST(refusal(header + line + "\n").starts_with("line 2: "));
		}
	}
	BOOST_TEST(refusal(header + "{\"dt\":[0.1]}\n{\"end\":1}\n{\"dt\":[0.1]}\n").starts_with("line 4: "));
}

BOOST_AUTO_TEST_CASE(TheHeader_ComesBackWhole_AndNamesWhatIsOtherHere)
{
	gs::recording_header header{ .engine = "0.3.0", .build = "gcc", .project = "Game", .level = "res://a.desc", .level_hash = "1",
		.modules = { { "game", "aa" } }, .seed = 0xffffffffffffffffull, .check_every = 60, .camera_world = "table", .actions = bindings(),
		.documents = { { "res://a.desc", "{\"a\": \"\xD0\xB9\"}\n" } }, .not_recorded = { "a texture painted by hand" } };
	std::string text;
	gs::recording_writer writer(into(text));
	BOOST_TEST(writer.begin(header) == "");
	BOOST_TEST(writer.add({ .dt = 0.1f }) == "");
	BOOST_TEST(writer.end("done") == "");
	const auto recording = read(text);
	const gs::recording_header& back = recording->header();
	BOOST_TEST(back.seed == header.seed);
	BOOST_TEST(back.check_every == 60u);
	BOOST_TEST(back.camera_world == "table");
	BOOST_TEST((back.documents == header.documents));
	BOOST_TEST((back.not_recorded == header.not_recorded));
	BOOST_REQUIRE(back.actions);
	BOOST_TEST(back.actions->id("Leave") == 1u);
	BOOST_TEST((back.actions->find(1)->bindings == header.actions->find(1)->bindings));
	BOOST_TEST(recording->end_reason() == "done");
	BOOST_TEST(gs::recording_differences(back, header).empty());

	gs::recording_header here = header;
	here.build = "msvc";
	here.level_hash = "2";
	here.modules = { { "game", "bb" }, { "extra", "cc" } };
	BOOST_TEST(gs::recording_differences(back, here).size() == 4u);
}

BOOST_AUTO_TEST_CASE(FramesWithoutAChange_ShareALine_AndTheirTimesAreExact)
{
	std::string text;
	gs::recording_writer writer(into(text));
	writer.begin({});
	std::vector<float> times;
	for (int i = 0; i < 500; ++i) {
		times.push_back(0.016666668f + 1e-7f * static_cast<float>(i));
		writer.add({ .dt = times.back() });
	}
	writer.end("done");
	BOOST_TEST(std::ranges::count(text, '\n') == 3);
	const auto recording = read(text);
	gs::recording::cursor frames(*recording);
	bool same = true;
	for (const float dt : times) {
		const gs::recorded_frame* frame = frames.next();
		BOOST_REQUIRE(frame);
		same = same && frame->dt == dt;
	}
	BOOST_TEST(same);
	BOOST_TEST(!frames.next());
}

BOOST_AUTO_TEST_CASE(ARecordingThatCannotBeWritten_Stops_AndTheGameGoesOn)
{
	host game;
	int lines = 0;
	gs::input_recorder tape(game.mgr, game.router, { .set = "level", .header = {}, .check_every = 1 },
		[&lines](std::string_view) { return ++lines > 2 ? std::string{ "the disk is full" } : std::string{}; });
	for (int i = 0; i < 5; ++i) game.frame(0.01f, &tape);
	BOOST_TEST(!tape.recording());
	BOOST_TEST(tape.error() == "the disk is full");
	BOOST_TEST(lines == 3);
	BOOST_TEST(!game.router.substitute_of("level"));
	BOOST_TEST(game.mgr.level_set().frames_run() == 5u);
}

BOOST_AUTO_TEST_CASE(ARecordingOverItsSize_Ends_AndReplaysWhatItHas)
{
	std::string text;
	host first;
	{
		gs::input_recorder tape(first.mgr, first.router, { .set = "level", .header = {}, .check_every = 5, .max_bytes = 2000 }, into(text));
		for (int i = 0; i < 1000 && tape.recording(); ++i) first.frame(0.01f, &tape);
		BOOST_TEST(!tape.recording());
		BOOST_TEST(tape.error() == "");
	}
	const auto recording = read(text);
	BOOST_TEST(recording->end_reason().find("size limit") != std::string::npos);
	host second;
	BOOST_TEST((replay(second, recording).status == gs::replay_status::matched));
}

BOOST_AUTO_TEST_CASE(TheFolder_KeepsTheNewestRecordings_AndNothingElseIsTouched)
{
	const test_util::temp_dir dir("input_replays");
	const auto folder = dir.path() / "replays";
	std::string error;
	for (const char* name : { "20260103.replay", "20260101.replay", "20260102.replay" }) {
		const auto sink = gs::recording_file(folder / name, error);
		BOOST_REQUIRE_MESSAGE(sink, error);
		gs::recording_writer writer(sink);
		writer.begin({});
		writer.add({ .dt = 0.5f });
		BOOST_TEST(writer.end("done") == "");
	}
	dir.write("replays/notes.txt", "mine");
	BOOST_TEST(!gs::recording_file(folder / "20260101.replay", error));
	BOOST_TEST(!error.empty());

	gs::prune_recordings(folder, 2);
	BOOST_TEST(!std::filesystem::exists(folder / "20260101.replay"));
	BOOST_TEST(std::filesystem::exists(folder / "notes.txt"));
	const auto recording = gs::read_recording(folder / "20260103.replay", error);
	BOOST_REQUIRE_MESSAGE(recording, error);
	BOOST_TEST(recording->frames() == 1u);
	BOOST_TEST(!gs::read_recording(folder / "none.replay", error));
}

// Not a limit: the number k_default_check_every is chosen by.
BOOST_AUTO_TEST_CASE(DigestOfAThousandEntities)
{
	host game;
	auto& reg = game.mgr.level_set().get("table").state();
	for (int i = 0; i < 1000; ++i) reg.emplace<walker>(reg.create(), walker{ .x = static_cast<float>(i) });
	const gs::state_digest first = gs::digest_of(game.mgr, game.mgr.level_set());
	const auto from = std::chrono::steady_clock::now();
	const gs::state_digest again = gs::digest_of(game.mgr, game.mgr.level_set());
	const auto took = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
	BOOST_TEST_MESSAGE("a digest of 1000 entities took " << took << " ms");
	BOOST_TEST(!gs::first_difference(first, again));

	reg.get<walker>(reg.view<walker>().front()).luck = 1;
	const auto difference = gs::first_difference(first, gs::digest_of(game.mgr, game.mgr.level_set()));
	BOOST_REQUIRE(difference.has_value());
	BOOST_TEST(difference->component == "test.walker");
}

BOOST_AUTO_TEST_SUITE_END()
