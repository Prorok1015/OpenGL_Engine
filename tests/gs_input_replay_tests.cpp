#include <boost/test/unit_test.hpp>
#include <snk/config/cfg_variables.h>
#include <snk/scene/scn_localization.h>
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
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_prefab_spawn.h>
#include <snk/scene/level/scn_scene_switch.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_component_schema.h>
#include <snk/scene/scn_time.h>
#include <snk/scene/ui/scn_ui_pointer.h>
#include <snk/scene/ui/scn_ui_text_input.h>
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
	if (actions && actions->pressed("Spawn")) static_cast<void>(scn::spawn_prefab(reg, test_util::ram_res_env::tag_of("thing.prefab.desc")));
}

std::shared_ptr<const inp::action_map> bindings()
{
	auto map = std::make_shared<inp::action_map>();
	map->add("Jump", { KB::SPACE });
	map->add("Leave", { KB::L });
	map->add("Spawn", { KB::P });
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
		put("thing.prefab.desc", R"({"__type":"prefab_desc","__version":5,"children":[{"name":"part"}]})");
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
		if (strings) {
			strings->update();
			loc::strings_changed event;
			if (strings->take_change(event)) {
				if (tape) tape->strings_changed(event.language);
				if (on_strings) on_strings(event);
			}
		}
		mgr.update(now.dt);
		if (after_worlds) after_worlds();
		if (tape) tape->end_frame();
		source->reset_frame_deltas();
	}

	// A frame the process does not come out of.
	void crash_in_a_frame(float dt, gs::input_tape& tape)
	{
		router.bind_game_view({ .set = "level" }, k_view);
		gs::tape_frame now{ std::chrono::duration<float>(dt), actions, { 800, 400 } };
		tape.begin_frame(now);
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
	// As the update stage takes a change of strings; null: a game without them.
	loc::localization* strings = nullptr;
	std::function<void(const loc::strings_changed&)> on_strings;
};

// What set_language left in the configuration.
void forget_language()
{
	cfg::clear_layer_value(cfg::value_layer::user, loc::k_language_setting);
	cfg::set_variable(loc::k_language_setting, "");
	cfg::clear_layer_value(cfg::value_layer::cli, loc::k_language_setting);
}

// A project of two languages, shown in English.
struct two_languages
{
	explicit two_languages(host& game, bool load = true)
		: service(*game.rs, put(game), "en")
	{
		if (!load) return;
		for (int i = 0; i < 5; ++i) {
			service.update();
			game.pump();
		}
		loc::strings_changed shown{};
		static_cast<void>(service.take_change(shown));
		BOOST_REQUIRE_EQUAL(service.language(), "en");
		game.strings = &service;
	}

	~two_languages() { forget_language(); }

	static res::tag put(host& game)
	{
		game.put("en.strings.desc", R"({"__type":"string_table_desc","language":"en","strings":{"play":"Play"}})");
		game.put("ru.strings.desc", R"({"__type":"string_table_desc","language":"ru","strings":{"play":"Go"}})");
		return game.put("localization.desc", R"({"__type":"localization_desc","base":"en","languages":[
			{"code":"en","name":"English","tables":["memory://t/en.strings.desc"]},
			{"code":"ru","name":"Russian","tables":["memory://t/ru.strings.desc"]}]})");
	}

	loc::localization service;
};

std::vector<std::pair<std::uint64_t, std::string>> marked_strings(const gs::recording& of)
{
	std::vector<std::pair<std::uint64_t, std::string>> out;
	gs::recording::cursor at(of);
	for (std::uint64_t frame = 0; const gs::recorded_frame* next = at.next(); ++frame) {
		if (next->strings) out.emplace_back(frame, *next->strings);
	}
	return out;
}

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
	auto out = gs::recording::read(std::string{ text }, error);
	BOOST_REQUIRE_MESSAGE(out, error);
	return out;
}

std::string refusal(std::string_view text)
{
	std::string error;
	BOOST_TEST(!gs::recording::read(std::string{ text }, error));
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

BOOST_AUTO_TEST_CASE(TheStringsAreShownInTheRecordedFrame_HoweverLongTheyLoad)
{
	std::string text;
	host first;
	two_languages recorded(first);
	{
		auto tape = recorder_of(first, text);
		for (int i = 0; i < 20; ++i) {
			if (i == 3) BOOST_REQUIRE(recorded.service.set_language("ru"));
			first.frame(0.01f, tape.get());
			// The tables come late.
			if (i > 8) first.pump();
		}
		tape->finish("done");
	}
	const auto marks = marked_strings(*read(text));
	BOOST_REQUIRE_EQUAL(marks.size(), 1u);
	BOOST_TEST(marks[0].second == "ru");
	forget_language();

	host second;
	two_languages replayed(second);
	gs::input_replayer tape(second.mgr, second.router, read(text),
		{ .set = "level", .unfinished = second.loads(), .strings = &replayed.service });
	std::optional<std::uint64_t> changed_at;
	second.on_strings = [&](const loc::strings_changed&) { changed_at = tape.report().frames; };
	// As the recorded run did: the game asks for the language, here from outside the recorded input.
	for (int i = 0; i < 200 && tape.report().status == gs::replay_status::running; ++i) {
		if (tape.report().frames == 3 && replayed.service.language() == "en") replayed.service.set_language("ru");
		second.frame(0.25f, &tape);
		second.pump();
	}
	BOOST_TEST((tape.report().status == gs::replay_status::matched), tape.report().message);
	BOOST_REQUIRE(changed_at.has_value());
	BOOST_TEST(*changed_at == marks[0].first);
}

BOOST_AUTO_TEST_CASE(AReplayThatHasAnotherLanguageReady_SaysSo)
{
	std::string text;
	host first;
	two_languages recorded(first);
	{
		auto tape = recorder_of(first, text);
		for (int i = 0; i < 8; ++i) {
			if (i == 2) BOOST_REQUIRE(recorded.service.set_language("ru"));
			first.frame(0.01f, tape.get());
			first.pump();
		}
		tape->finish("done");
	}
	forget_language();

	host second;
	two_languages replayed(second);
	gs::input_replayer tape(second.mgr, second.router, read(text),
		{ .set = "level", .unfinished = second.loads(), .strings = &replayed.service });
	for (int i = 0; i < 200 && tape.report().status == gs::replay_status::running; ++i) {
		second.frame(0.25f, &tape);
		second.pump();
	}
	BOOST_TEST((tape.report().status == gs::replay_status::diverged), tape.report().message);
	BOOST_TEST(tape.report().message.find("'ru'") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(ATableReadAgainInTheRecordedRunAlone_IsNamed_NotTakenForTheChangeAfterIt)
{
	std::string text;
	host first;
	two_languages recorded(first);
	{
		auto tape = recorder_of(first, text);
		for (int i = 0; i < 20; ++i) {
			if (i == 3) first.rs->signal_changed(res::tag{ "memory://t/en.strings.desc" });
			if (i == 10) BOOST_REQUIRE(recorded.service.set_language("ru"));
			first.frame(0.01f, tape.get());
			first.pump();
		}
		tape->finish("done");
	}
	const auto marks = marked_strings(*read(text));
	BOOST_REQUIRE_EQUAL(marks.size(), 2u);
	BOOST_TEST(marks[0].second == "en");
	forget_language();

	host second;
	two_languages replayed(second);
	gs::input_replayer tape(second.mgr, second.router, read(text),
		{ .set = "level", .unfinished = second.loads(), .strings = &replayed.service });
	for (int i = 0; i < 200 && tape.report().status == gs::replay_status::running; ++i) {
		if (tape.report().frames == 10) replayed.service.set_language("ru");
		second.frame(0.25f, &tape);
		second.pump();
	}
	BOOST_TEST((tape.report().status == gs::replay_status::diverged), tape.report().message);
	BOOST_TEST(tape.report().frames == marks[0].first);
	BOOST_TEST(tape.report().message.find("none to show") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(ASlowReplayOfAFastRecording_HoldsTheWorldsInTheMarkedFrame)
{
	std::string text;
	host first;
	two_languages recorded(first);
	{
		auto tape = recorder_of(first, text);
		for (int i = 0; i < 10; ++i) {
			if (i == 3) BOOST_REQUIRE(recorded.service.set_language("ru"));
			first.frame(0.01f, tape.get());
			first.pump();
		}
		tape->finish("done");
	}
	const auto marks = marked_strings(*read(text));
	BOOST_REQUIRE_EQUAL(marks.size(), 1u);
	forget_language();

	host second;
	two_languages replayed(second);
	gs::input_replayer tape(second.mgr, second.router, read(text),
		{ .set = "level", .unfinished = second.loads(), .strings = &replayed.service });
	std::optional<std::uint64_t> changed_at;
	second.on_strings = [&](const loc::strings_changed&) { changed_at = tape.report().frames; };
	int runs = 0;
	for (; runs < 400 && tape.report().status == gs::replay_status::running; ++runs) {
		if (tape.report().frames == 3 && replayed.service.language() == "en") replayed.service.set_language("ru");
		second.frame(0.25f, &tape);
		if (runs % 7 == 6) second.pump();
	}
	BOOST_TEST((tape.report().status == gs::replay_status::matched), tape.report().message);
	BOOST_TEST(runs > static_cast<int>(tape.report().frames));
	BOOST_REQUIRE(changed_at.has_value());
	BOOST_TEST(*changed_at == marks[0].first);
}

BOOST_AUTO_TEST_CASE(TablesThatDoNotLoad_DoNotHoldAReplay)
{
	std::string text;
	host first;
	two_languages recorded(first);
	first.put("ru.strings.desc", "not json");
	{
		auto tape = recorder_of(first, text);
		for (int i = 0; i < 10; ++i) {
			if (i == 3) BOOST_REQUIRE(recorded.service.set_language("ru"));
			first.frame(0.01f, tape.get());
			first.pump();
		}
		tape->finish("done");
	}
	forget_language();

	host second;
	two_languages replayed(second);
	second.put("ru.strings.desc", "not json");
	gs::input_replayer tape(second.mgr, second.router, read(text),
		{ .set = "level", .unfinished = second.loads(), .strings = &replayed.service });
	for (int i = 0; i < 200 && tape.report().status == gs::replay_status::running; ++i) {
		if (tape.report().frames == 3 && replayed.service.language() == "en") replayed.service.set_language("ru");
		second.frame(0.25f, &tape);
		second.pump();
	}
	BOOST_TEST((tape.report().status == gs::replay_status::matched), tape.report().message);
	BOOST_TEST(replayed.service.language() == "ru");
}

// A handler of the change may be what brings the game down: the mark is in the file before it runs.
BOOST_AUTO_TEST_CASE(TheMarkOfAChange_IsWrittenBeforeTheWorldsHearIt)
{
	std::string text;
	host first;
	two_languages recorded(first);
	auto tape = recorder_of(first, text);
	std::string at_the_change;
	first.on_strings = [&](const loc::strings_changed&) { at_the_change = text; };
	for (int i = 0; i < 8; ++i) {
		if (i == 2) BOOST_REQUIRE(recorded.service.set_language("ru"));
		first.frame(0.01f, tape.get());
		first.pump();
	}
	tape->finish("done");
	BOOST_TEST(at_the_change.find("\"strings\":") != std::string::npos);
	BOOST_TEST(marked_strings(*read(text)).size() == 1u);
}

BOOST_AUTO_TEST_CASE(ALevelSwitchAndAChangeOfStringsInOneFrame_BothWaitForWhatTheyNeed)
{
	std::string text;
	host first;
	two_languages recorded(first);
	{
		auto tape = recorder_of(first, text);
		for (int i = 0; i < 10; ++i) {
			if (i == 3) {
				first.key(KB::L, true);
				BOOST_REQUIRE(recorded.service.set_language("ru"));
			}
			first.frame(0.01f, tape.get());
			first.pump();
		}
		tape->finish("done");
	}
	const auto recording = read(text);
	std::optional<std::uint64_t> both;
	gs::recording::cursor at(*recording);
	for (std::uint64_t frame = 0; const gs::recorded_frame* next = at.next(); ++frame) {
		if (next->level_switched && next->strings) both = frame;
	}
	BOOST_REQUIRE(both.has_value());
	forget_language();

	host second;
	two_languages replayed(second);
	gs::input_replayer tape(second.mgr, second.router, recording,
		{ .set = "level", .unfinished = second.loads(), .strings = &replayed.service });
	std::optional<std::uint64_t> changed_at;
	second.on_strings = [&](const loc::strings_changed&) { changed_at = tape.report().frames; };
	bool asked = false;
	for (int i = 0; i < 200 && tape.report().status == gs::replay_status::running; ++i) {
		second.pump();
		// After the pump: the level is loaded, the tables are not.
		if (!asked && tape.report().frames == *both) asked = replayed.service.set_language("ru");
		second.frame(0.25f, &tape);
	}
	BOOST_TEST((tape.report().status == gs::replay_status::matched), tape.report().message);
	BOOST_REQUIRE(changed_at.has_value());
	BOOST_TEST(*changed_at == *both);
}

BOOST_AUTO_TEST_CASE(StringsStillLoadingWhenTheReplayStarts_AreShownBeforeItsFirstFrame)
{
	std::string text;
	host first;
	two_languages recorded(first);
	{
		auto tape = recorder_of(first, text);
		for (int i = 0; i < 6; ++i) {
			first.frame(0.01f, tape.get());
			first.pump();
		}
		tape->finish("done");
	}

	host second;
	two_languages replayed(second, false);
	gs::input_replayer tape(second.mgr, second.router, read(text),
		{ .set = "level", .unfinished = second.loads(), .strings = &replayed.service });
	second.strings = &replayed.service;
	for (int i = 0; i < 200 && tape.report().status == gs::replay_status::running; ++i) {
		second.frame(0.25f, &tape);
		second.pump();
	}
	BOOST_TEST((tape.report().status == gs::replay_status::matched), tape.report().message);
	BOOST_TEST(replayed.service.language() == "en");
}

BOOST_AUTO_TEST_CASE(AReplayOfStringsUnderAnOverriddenLanguage_ShowsTheChangeInItsFrame)
{
	std::string text;
	host first;
	two_languages recorded(first);
	{
		auto tape = recorder_of(first, text);
		for (int i = 0; i < 10; ++i) {
			if (i == 3) BOOST_REQUIRE(recorded.service.set_language("ru"));
			first.frame(0.01f, tape.get());
			first.pump();
		}
		tape->finish("done");
	}
	const auto marks = marked_strings(*read(text));
	BOOST_REQUIRE_EQUAL(marks.size(), 1u);
	forget_language();

	host second;
	two_languages replayed(second);
	replayed.service.override_language("en");
	gs::input_replayer tape(second.mgr, second.router, read(text),
		{ .set = "level", .unfinished = second.loads(), .strings = &replayed.service });
	std::optional<std::uint64_t> changed_at;
	second.on_strings = [&](const loc::strings_changed& event) {
		if (event.language_changed) changed_at = tape.report().frames;
	};
	for (int i = 0; i < 200 && tape.report().status == gs::replay_status::running; ++i) {
		if (tape.report().frames == 3 && replayed.service.language() == "en") replayed.service.set_language("ru");
		second.frame(0.25f, &tape);
		second.pump();
	}
	BOOST_TEST((tape.report().status == gs::replay_status::matched), tape.report().message);
	BOOST_REQUIRE(changed_at.has_value());
	BOOST_TEST(*changed_at == marks[0].first);
	replayed.service.end_override();
}

BOOST_AUTO_TEST_CASE(StringsThatNeverLoad_EndAReplayAsStuck)
{
	std::string text;
	host first;
	two_languages recorded(first);
	{
		auto tape = recorder_of(first, text);
		for (int i = 0; i < 10; ++i) {
			if (i == 3) BOOST_REQUIRE(recorded.service.set_language("ru"));
			first.frame(0.01f, tape.get());
			first.pump();
		}
		tape->finish("done");
	}
	const auto marks = marked_strings(*read(text));
	BOOST_REQUIRE_EQUAL(marks.size(), 1u);
	forget_language();

	host second;
	two_languages replayed(second);
	std::chrono::steady_clock::time_point now{};
	gs::input_replayer tape(second.mgr, second.router, read(text),
		{ .set = "level", .patience = std::chrono::seconds{ 5 }, .clock = [&now] { return now; }, .strings = &replayed.service });
	for (int i = 0; i < 50 && tape.report().frames < marks[0].first; ++i) {
		second.frame(0.25f, &tape);
		second.pump();
	}
	BOOST_REQUIRE(replayed.service.set_language("ru"));
	for (int i = 0; i < 20 && tape.report().status == gs::replay_status::running; ++i) {
		second.frame(0.25f, &tape);
		now += std::chrono::seconds{ 1 };
	}
	BOOST_TEST((tape.report().status == gs::replay_status::stuck), tape.report().message);
	BOOST_TEST(tape.report().message.find("its strings") != std::string::npos, tape.report().message);
}

BOOST_AUTO_TEST_CASE(AFileThatBreaksOffInTheMarkOfAChange_ReadsAndReplaysWithoutIt)
{
	std::string text;
	host first;
	two_languages recorded(first);
	{
		auto tape = recorder_of(first, text);
		for (int i = 0; i < 6; ++i) {
			if (i == 3) BOOST_REQUIRE(recorded.service.set_language("ru"));
			first.frame(0.01f, tape.get());
			first.pump();
		}
		tape->finish("done");
	}
	const std::size_t mark = text.find("\"strings\":");
	BOOST_REQUIRE(mark != std::string::npos);
	const auto recording = read(text.substr(0, mark + 4));
	BOOST_TEST(marked_strings(*recording).empty());
	forget_language();

	host second;
	two_languages replayed(second);
	const gs::replay_report report = replay(second, recording);
	BOOST_TEST((report.status != gs::replay_status::stuck), report.message);
}

BOOST_AUTO_TEST_CASE(ABrokenManifestWhileAReplayHolds_LeavesTheStringsShown)
{
	host game;
	two_languages held(game);
	held.service.hold_strings(true);
	game.put("localization.desc", "not json");
	game.rs->signal_changed(res::tag{ "memory://t/localization.desc" });
	for (int i = 0; i < 5; ++i) {
		held.service.update();
		game.pump();
	}
	BOOST_TEST(held.service.language() == "en");
	held.service.hold_strings(false);
	for (int i = 0; i < 5; ++i) {
		held.service.update();
		game.pump();
	}
	BOOST_TEST(held.service.language() == "");
}

BOOST_AUTO_TEST_CASE(ARecordingOfVersion1_HoldsNoStrings)
{
	std::string text;
	host first;
	{
		auto tape = recorder_of(first, text);
		for (int i = 0; i < 10; ++i) first.frame(0.01f, tape.get());
		tape->finish("done");
	}
	const std::string_view version = "\"version\":3";
	BOOST_REQUIRE(text.find(version) != std::string::npos);
	text.replace(text.find(version), version.size(), "\"version\":1");

	host second;
	two_languages replayed(second);
	gs::input_replayer tape(second.mgr, second.router, read(text),
		{ .set = "level", .unfinished = second.loads(), .strings = &replayed.service });
	BOOST_REQUIRE(replayed.service.set_language("ru"));
	for (int i = 0; i < 5; ++i) {
		second.frame(0.25f, &tape);
		second.pump();
	}
	BOOST_TEST(replayed.service.language() == "ru");
}

BOOST_AUTO_TEST_CASE(ALanguageChosenRightBeforeTheRecording_IsTheOneOfItsHeader)
{
	std::string text;
	host first;
	two_languages recorded(first);
	BOOST_REQUIRE(recorded.service.set_language("ru"));
	{
		gs::input_recorder tape(first.mgr, first.router,
			{ .set = "level", .header = {}, .unfinished = first.loads(), .strings = &recorded.service }, into(text));
		for (int i = 0; i < 30; ++i) {
			first.frame(0.01f, &tape);
			// The tables come late.
			if (i > 8) first.pump();
		}
		tape.finish("done");
	}
	const auto recording = read(text);
	BOOST_TEST(recording->header().language == "ru");
	BOOST_TEST(marked_strings(*recording).empty());
}

BOOST_AUTO_TEST_CASE(AChangeOfStringsInAFileIsOfTheFrameBeforeIt_AndOnce)
{
	const std::string header = R"({"format":"snk.input_recording","version":2})" "\n";
	const std::string frame = R"({"f":0,"dt":0.01})" "\n";
	BOOST_TEST(marked_strings(*read(header + frame + R"({"strings":0,"language":"ru"})" "\n")).size() == 1u);
	for (const char* bad : { R"({"strings":1,"language":"ru"})", R"({"strings":0})",
			R"({"strings":0,"language":"a-language-code-far-too-long-to-be-one"})" }) {
		BOOST_TEST(!refusal(header + frame + bad + "\n").empty());
	}
	BOOST_TEST(!refusal(header + R"({"strings":0,"language":"ru"})" "\n" + frame).empty());
	const std::string twice = R"({"strings":0,"language":"ru"})" "\n";
	BOOST_TEST(refusal(header + frame + twice + twice).find("twice") != std::string::npos);
	const std::string old = R"({"format":"snk.input_recording","version":1})" "\n";
	BOOST_TEST(!refusal(old + frame + twice).empty());
}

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

// #1896: the recording holds the frames the worlds got, so a tap shorter than a frame replays as it ran.
BOOST_AUTO_TEST_CASE(ATapShorterThanAFrame_IsInTheRecording_AndReplaysTheSame)
{
	std::string text;
	host first;
	{
		auto tape = recorder_of(first, text, 1);
		for (int i = 0; i < 6; ++i) {
			if (i == 1) {
				first.cursor({ 100, 50 });
				first.button(true);
				first.button(false);
				first.key(KB::SPACE, true);
				first.key(KB::SPACE, false);
			}
			first.frame(0.01f, tape.get());
			first.pump();
		}
		tape->finish("done");
	}
	const walker recorded = first.walker_of("table");
	BOOST_TEST(recorded.clicks == 1);
	BOOST_TEST(recorded.jumps == 1);

	host second;
	const gs::replay_report report = replay(second, read(text));
	BOOST_TEST((report.status == gs::replay_status::matched), report.message);
	BOOST_TEST(second.walker_of("table").clicks == recorded.clicks);
	BOOST_TEST(second.walker_of("table").jumps == recorded.jumps);
}

// #2249: what is typed for a world that takes the keyboard is part of the run; nothing else typed is.
BOOST_AUTO_TEST_CASE(TypedTextIsRecordedForAWorldThatTakesTheKeyboard_AndReplayed)
{
	const auto take_keyboard = [](host& game) -> entt::registry& {
		auto& reg = game.mgr.get_set("level").get("table").state();
		reg.ctx().insert_or_assign(inp::input_capture{ {}, true });
		const entt::entity field = reg.create();
		reg.emplace<scn::ui_text_input>(field);
		reg.ctx().emplace<scn::ui_focus>(field);
		return reg;
	};
	const auto play = [](host& game, std::string& text) {
		auto tape = recorder_of(game, text);
		for (int i = 0; i < 6; ++i) {
			if (i == 2) {
				game.send(core::inp::char_event{ U'h' });
				game.send(core::inp::char_event{ U'\u0436' });
				game.send(core::inp::key_repeat_event{ KB::BACKSPACE });
			}
			game.frame(0.01f, tape.get());
			game.pump();
		}
		tape->finish("done");
	};

	std::string text;
	host first;
	take_keyboard(first);
	play(first, text);
	BOOST_TEST(text.find("\"text\":[\"h\xD0\xB6\",[") != std::string::npos, text);

	std::string without;
	host deaf;
	play(deaf, without);
	BOOST_TEST(without.find("\"text\"") == std::string::npos, without);

	host second;
	entt::registry& reg = take_keyboard(second);
	// A person who types into a panel of the editor while the recording plays.
	second.router.set_host_typing([] { return true; });
	gs::input_replayer tape(second.mgr, second.router, read(text), { .set = "level", .unfinished = second.loads() });
	std::vector<inp::text_event> heard;
	for (int i = 0; i < 100 && tape.report().status == gs::replay_status::running; ++i) {
		second.frame(0.25f, &tape);
		second.pump();
		if (const auto* input = reg.ctx().find<inp::text_input>()) heard.insert(heard.end(), input->events.begin(), input->events.end());
	}
	BOOST_REQUIRE_EQUAL(heard.size(), 2u);
	BOOST_TEST(heard[0].characters == "h\xD0\xB6");
	BOOST_TEST((heard[1].what == inp::text_event::kind::key && heard[1].key == KB::BACKSPACE));
}

// #2267: the gamepad is part of the run, its coming and going too.
BOOST_AUTO_TEST_CASE(TheGamepadIsRecordedAndReplayed)
{
	std::string text;
	std::vector<float> recorded;
	const auto stick = [](host& game) {
		return game.mgr.get_set("level").get("table").state().ctx().get<inp::input_state>().gamepad.axes[0];
	};
	{
		host first;
		auto tape = recorder_of(first, text);
		for (int i = 0; i < 6; ++i) {
			inp::gamepad_state pad;
			if (i >= 1 && i < 4) {
				pad.connected = true;
				pad.axes[0] = 0.5f;
				pad.buttons[2] = i == 2;
			}
			first.source->set_gamepad(pad);
			first.frame(0.01f, tape.get());
			recorded.push_back(stick(first));
			first.pump();
		}
		tape->finish("done");
	}
	BOOST_TEST(text.find("\"pad\":null") != std::string::npos, text);
	BOOST_TEST(text.find("\"press\":0.5") != std::string::npos, text);
	BOOST_TEST(std::ranges::count(recorded, 0.5f) == 3);

	host second;
	gs::input_replayer tape(second.mgr, second.router, read(text), { .set = "level", .unfinished = second.loads() });
	std::vector<float> heard;
	for (int i = 0; i < 100 && tape.report().status == gs::replay_status::running; ++i) {
		second.frame(0.25f, &tape);
		second.pump();
		if (tape.report().status == gs::replay_status::running) heard.push_back(stick(second));
	}
	BOOST_TEST((heard == recorded), boost::test_tools::per_element());
}

// #2267: an action the gamepad fires is fired the same by a replay, at the threshold of the recording.
BOOST_AUTO_TEST_CASE(AnActionOfTheGamepadIsReplayed_AtTheRecordedThreshold)
{
	auto map = std::make_shared<inp::action_map>();
	map->add("Jump", { inp::GAMEPAD_AXES::LEFT_X_POS });
	std::string text;
	int jumps = 0;
	{
		host first;
		first.actions = map;
		auto tape = recorder_of(first, text);
		for (const float x : { 0.f, 0.f, 0.6f, 0.f, 0.75f, 0.f, 0.f }) {
			inp::gamepad_state pad;
			pad.connected = true;
			pad.axes[0] = x;
			first.source->set_gamepad(pad, 0.7f);
			first.frame(0.01f, tape.get());
			first.pump();
		}
		tape->finish("done");
		jumps = first.walker_of("table").jumps;
	}
	BOOST_TEST(jumps == 1);

	host second;
	gs::input_replayer tape(second.mgr, second.router, read(text), { .set = "level", .unfinished = second.loads() });
	for (int i = 0; i < 100 && tape.report().status == gs::replay_status::running; ++i) {
		second.frame(0.25f, &tape);
		second.pump();
	}
	BOOST_TEST(second.walker_of("table").jumps == jumps);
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

BOOST_AUTO_TEST_CASE(TheScaleOfTheMonitorOfTheRecording_IsTheOneReplayed)
{
	std::string text;
	host first;
	auto tape = recorder_of(first, text);
	for (const float scale : { 1.5f, 1.5f, 1.f }) {
		gs::tape_frame now{ std::chrono::duration<float>(0.01f), first.actions, { 800, 400 }, scale };
		tape->begin_frame(now);
		first.mgr.update(now.dt);
		tape->end_frame();
	}
	tape->finish("done");

	host second;
	gs::input_replayer replayed(second.mgr, second.router, read(text), { .set = "level" });
	std::vector<float> seen;
	for (int i = 0; i < 3; ++i) {
		gs::tape_frame now{ std::chrono::duration<float>(0.01f), second.actions, { 800, 400 }, 1.f };
		replayed.begin_frame(now);
		seen.push_back(now.ui_scale);
		second.mgr.update(now.dt);
		replayed.end_frame();
	}
	BOOST_TEST((seen == std::vector<float>{ 1.5f, 1.5f, 1.f }));
}

BOOST_AUTO_TEST_CASE(ACameraTheReplayDoesNotHave_IsADivergence)
{
	std::string text;
	host first;
	add_camera(first) = { 640, 360 };
	{
		auto tape = recorder_of(first, text, 1);
		first.frame(0.01f, tape.get());
		tape->finish("done");
	}
	host second;
	const gs::replay_report report = replay(second, read(text));
	BOOST_TEST((report.status == gs::replay_status::diverged));
	BOOST_TEST(report.message.find("camera") != std::string::npos, report.message);
	BOOST_TEST(report.message.find("'table'") != std::string::npos, report.message);
}

BOOST_AUTO_TEST_CASE(AFileThatNamesACameraOfTheEditor_DoesNotReachIt)
{
	host game;
	game.mgr.catalog().add_editor_only<editor_mark>("test.editor_mark");
	auto& reg = game.mgr.get_set("level").get("table").state();
	const entt::entity camera = reg.create();
	reg.emplace<editor_mark>(camera);
	reg.emplace<scn::camera_component>(camera).m_viewport.size = { 300, 200 };
	std::string text;
	gs::recording_writer writer(into(text));
	writer.begin({});
	writer.add({ .dt = 0.1f, .views = { { "table", entt::to_integral(camera), { 0, 0, 1000, 1000 } } } });
	writer.end("done");
	const gs::replay_report report = replay(game, read(text));
	BOOST_TEST((report.status == gs::replay_status::diverged));
	BOOST_TEST((reg.get<scn::camera_component>(camera).m_viewport.size == glm::ivec2{ 300, 200 }));
}

// The game pauses, a person goes on, the game pauses again.
BOOST_AUTO_TEST_CASE(APauseOfTheGameAfterARecordedResume_HappensAgain)
{
	const auto pauses = [](host& game) {
		game.after_worlds = [&game] {
			const std::uint64_t run = game.mgr.level_set().frames_run();
			if (run == 3 || run == 6) game.mgr.level_set().set_mode(ecs::run_mode::pause);
		};
	};
	std::string text;
	host first;
	pauses(first);
	{
		auto tape = recorder_of(first, text, 1);
		for (int i = 0; i < 12; ++i) {
			if (i == 5) first.mgr.level_set().set_mode(ecs::run_mode::play);
			first.frame(0.01f, tape.get());
		}
		tape->finish("done");
	}
	BOOST_TEST(first.mgr.level_set().frames_run() == 6u);

	host second;
	pauses(second);
	const gs::replay_report report = replay(second, read(text));
	BOOST_TEST((report.status == gs::replay_status::matched), report.message);
	BOOST_TEST(second.mgr.level_set().frames_run() == 6u);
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

// The cursor lies over the game view while a person types into a field of the inspector.
BOOST_AUTO_TEST_CASE(KeysTypedIntoAFieldOfTheHost_AreNotInTheFile_WhereverTheCursorIs)
{
	std::string text;
	host game;
	bool typing = true;
	gs::input_recorder tape(game.mgr, game.router, { .set = "level", .header = {}, .host_has_keyboard = [&typing] { return typing; } }, into(text));
	game.cursor({ 100, 50 });
	game.key(KB::P, true);
	game.frame(0.01f, &tape);
	typing = false;
	game.frame(0.01f, &tape);
	game.key(KB::P, false);
	game.frame(0.01f, &tape);
	BOOST_TEST(text.find("\"keys\"") == std::string::npos);
	game.key(KB::D, true);
	game.frame(0.01f, &tape);
	BOOST_TEST(text.find("\"keys\"") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AKeyTheGameHadWhenTheCursorLeft_IsDownWhenItComesBack_AsWithoutARecording)
{
	const auto play = [](host& game, gs::input_tape* tape) {
		game.cursor({ 100, 50 });
		game.key(KB::D, true);
		game.frame(0.01f, tape);
		game.cursor({ 700, 50 });
		game.frame(0.01f, tape);
		const float outside = game.walker_of("table").x;
		game.cursor({ 100, 50 });
		game.frame(0.01f, tape);
		BOOST_TEST(game.walker_of("table").x > outside);
		return game.walker_of("table").x;
	};
	host plain;
	const float without = play(plain, nullptr);
	std::string text;
	host game;
	auto tape = recorder_of(game, text);
	BOOST_TEST(play(game, tape.get()) == without);
}

BOOST_AUTO_TEST_CASE(TheFrameTheGameDiesIn_IsInTheFile)
{
	std::string text;
	std::string left;
	{
		host game;
		auto tape = recorder_of(game, text, 2);
		game.cursor({ 100, 50 });
		for (int i = 0; i < 3; ++i) game.frame(0.01f, tape.get());
		game.button(true);
		game.crash_in_a_frame(0.02f, *tape);
		left = text;
	}
	const auto recording = read(left);
	BOOST_TEST(recording->frames() == 4u);
	BOOST_TEST(recording->end_reason().empty());
	gs::recording::cursor frames(*recording);
	const gs::recorded_frame* last = nullptr;
	for (int i = 0; i < 4; ++i) last = frames.next();
	BOOST_REQUIRE(last);
	BOOST_TEST(last->input.mouse[static_cast<std::size_t>(MB::LEFT)]);

	host second;
	const gs::replay_report report = replay(second, recording);
	BOOST_TEST((report.status == gs::replay_status::matched), report.message);
	BOOST_TEST(report.frames == 4u);
	BOOST_TEST(report.unchecked_frames == 2u);
	BOOST_TEST(!report.message.empty());
	BOOST_TEST(second.walker_of("table").clicks == 1);
}

// The node id of a spawned prefab is random (desc::new_node_id): no part of the state that is compared.
BOOST_AUTO_TEST_CASE(APrefabTheGameSpawns_IsReplayedThoughItsNodeIdIsAnother)
{
	const auto ids_of = [](host& game) {
		std::vector<std::vector<std::uint64_t>> out;
		auto& reg = game.mgr.get_set("level").get("table").state();
		for (const auto [entity, id] : reg.view<scn::spawned_root_component, scn::node_id_component>().each()) out.push_back(id.path);
		return out;
	};
	std::string text;
	host first;
	{
		auto tape = recorder_of(first, text, 2);
		first.frame(0.01f, tape.get());
		first.key(KB::P, true);
		for (int i = 0; i < 4; ++i) first.frame(0.01f, tape.get());
		tape->finish("done");
	}
	host second;
	const gs::replay_report report = replay(second, read(text));
	BOOST_TEST((report.status == gs::replay_status::matched), report.message);
	BOOST_REQUIRE(ids_of(first).size() == 1u);
	BOOST_REQUIRE(ids_of(second).size() == 1u);
	BOOST_TEST((ids_of(first) != ids_of(second)));
}

BOOST_AUTO_TEST_CASE(ActionsBoundAnewDuringTheRun_AreReplayedFromThatFrame)
{
	std::string text;
	host first;
	{
		auto tape = recorder_of(first, text, 2);
		const auto loaded = std::exchange(first.actions, nullptr);
		first.cursor({ 100, 50 });
		first.key(KB::SPACE, true);
		first.frame(0.01f, tape.get());
		first.key(KB::SPACE, false);
		first.frame(0.01f, tape.get());
		first.actions = loaded;
		first.frame(0.01f, tape.get());
		auto other = std::make_shared<inp::action_map>();
		other->add("Jump", { KB::J });
		first.actions = other;
		// A key that is down when its binding comes gives no press.
		first.frame(0.01f, tape.get());
		first.key(KB::J, true);
		first.frame(0.01f, tape.get());
		first.frame(0.01f, tape.get());
		tape->finish("done");
		BOOST_TEST(first.walker_of("table").jumps == 1);
	}
	host second;
	const gs::replay_report report = replay(second, read(text));
	BOOST_TEST((report.status == gs::replay_status::matched), report.message);
	BOOST_TEST(second.walker_of("table").jumps == 1);
}

BOOST_AUTO_TEST_CASE(ATapeThatEnds_TakesOutOnlyWhatIsItsOwn)
{
	std::string text;
	host game;
	int asked = 0;
	const int other = 0;
	{
		auto tape = recorder_of(game, text);
		game.frame(0.01f, tape.get());
		game.router.substitute({ .set = "level", .state = {}, .feed = {}, .owner = &other });
		game.mgr.set_level_switch_gate([&asked](scn::context_set&) { ++asked; return true; }, &other);
	}
	BOOST_TEST(game.router.substitute_of("level") != nullptr);
	game.router.clear_substitute(&other);
	BOOST_TEST(!game.router.substitute_of("level"));
	BOOST_REQUIRE(scn::request_level(game.mgr.level_set().get("table").state(), test_util::ram_res_env::tag_of("second.desc")));
	for (int i = 0; i < 5; ++i) {
		game.frame(0.01f);
		game.pump();
	}
	BOOST_TEST(asked == 1);
}

BOOST_AUTO_TEST_CASE(WorldsThatStandStill_WriteNothing_AndWorldsMadeAnewEndTheRecording)
{
	std::string text;
	host game;
	game.mgr.create_set("play", nullptr);
	gs::input_recorder tape(game.mgr, game.router, { .set = "play", .header = {} }, into(text));
	game.frame(0.01f, &tape);
	game.mgr.get_set("play").set_active(false);
	game.frame(0.01f, &tape);
	BOOST_TEST(tape.frames() == 1u);
	game.mgr.get_set("play").set_active(true);
	game.frame(0.01f, &tape);
	BOOST_TEST(tape.frames() == 2u);

	game.mgr.destroy_set("play");
	game.mgr.create_set("play", nullptr);
	game.frame(0.01f, &tape);
	BOOST_TEST(!tape.recording());
	BOOST_TEST(tape.frames() == 2u);
	const auto recording = read(text);
	BOOST_TEST(recording->end_reason().find("made anew") != std::string::npos);
	// Nothing of the new worlds passed for the state after the last frame.
	BOOST_TEST(!recording->last_check().has_value());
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
	BOOST_TEST(refusal("{\"format\":\"snk.input_recording\",\"version\":4}\n").find("newer engine") != std::string::npos);
	for (const char* line : { "[]", "{", "{}", R"({"f":1,"dt":0.1})", R"({"f":0,"dt":-1})", R"({"f":0,"dt":"x"})", R"({"dt":[0.1]})", R"({"dt":-2})",
			 R"({"f":0,"dt":0.1,"keys":[100000]})", R"({"f":0,"dt":0.1,"buttons":[-100000]})", R"({"f":0,"dt":0.1,"at":[1]})",
			 R"({"f":0,"dt":0.1,"feed":{"from":"elsewhere"}})", R"({"f":0,"dt":0.1,"run":{"mode":"fly"}})", R"({"f":0,"dt":0.1,"run":{"mode":"play","time_scale":-1}})",
			 R"({"f":0,"dt":0.1,"window":[20000,1]})", R"({"f":0,"dt":0.1,"window":[-1,1]})", R"({"f":0,"dt":0.1,"ui_scale":0})", R"({"f":0,"dt":0.1,"ui_scale":100})", R"({"switched":0})",
			 R"({"f":0,"dt":0.1,"feed":{"from":"binding","rect":[0,0,2147483647,1]}})", R"({"f":0,"dt":0.1,"feed":{"from":"binding","rect":[5,0,1,1]}})",
			 R"({"f":0,"dt":0.1,"views":[1]})", R"({"f":0,"dt":0.1,"views":[{"rect":[0,0,100000,1]}]})", R"({"f":0,"dt":0.1,"views":[{"rect":[0,0,16384,16384]}]})",
			 R"({"f":0,"dt":0.1,"views":[{"rect":[0,0,8192,8192]},{"rect":[0,0,8192,8192]},{"rect":[0,0,1,1]}]})", R"({"mark":3,"text":"a"})",
			 R"({"check":0,"worlds":{}})",
			 R"({"f":0,"dt":0.1,"text":["a\u0007"]})", R"({"f":0,"dt":0.1,"text":[""]})", R"({"f":0,"dt":0.1,"text":[[9999,0]]})",
			 R"({"f":0,"dt":0.1,"text":[[1,8]]})", R"({"f":0,"dt":0.1,"text":[5]})", R"({"f":0,"dt":0.1,"text":"a"})" }) {
		BOOST_TEST_CONTEXT(line) {
			BOOST_TEST(refusal(header + line + "\n").starts_with("line 2: "));
		}
	}
	const auto many = [](std::string_view item, std::size_t count) {
		std::string out;
		for (std::size_t i = 0; i < count; ++i) out += (i == 0 ? "" : ",") + std::string{ item };
		return "[" + out + "]";
	};
	for (const std::string& line : { "\"keys\":" + many("1", 1000), "\"buttons\":" + many("1", 1000), "\"injected\":" + many(R"(["w","a",true])", 5000),
			 "\"actions\":" + many(R"(["a",[]])", 2000), "\"actions\":[[\"a\"," + many("[1,1,0]", 100) + "]]", "\"note\":\"" + std::string(2'000'000, 'x') + "\"" }) {
		BOOST_TEST_CONTEXT(line.substr(0, 40)) {
			BOOST_TEST(refusal(header + "{\"f\":0,\"dt\":0.1," + line + "}\n").starts_with("line 2: "));
		}
	}
	BOOST_TEST(refusal(header + "{\"dt\":0.1}\n{\"end\":1}\n{\"dt\":0.1}\n").starts_with("line 4: "));
}

BOOST_AUTO_TEST_CASE(TheHeader_ComesBackWhole_AndNamesWhatIsOtherHere)
{
	gs::recording_header header{ .engine = "0.3.0", .build = "gcc", .project = "Game", .level = "res://a.desc", .level_hash = "1",
		.modules = { { "game", "aa" } }, .seed = 0xffffffffffffffffull, .check_every = 60, .camera_world = "table",
		.documents = { { "res://a.desc", "{\"a\": \"\xD0\xB9\"}\n" } }, .not_recorded = { "a texture painted by hand" }, .language = "ru" };
	std::string text;
	gs::recording_writer writer(into(text));
	BOOST_TEST(writer.begin(header) == "");
	BOOST_TEST(writer.add({ .dt = 0.1f, .actions = bindings() }) == "");
	BOOST_TEST(writer.end("done") == "");
	const auto recording = read(text);
	const gs::recording_header& back = recording->header();
	BOOST_TEST(back.seed == header.seed);
	BOOST_TEST(back.check_every == 60u);
	BOOST_TEST(back.camera_world == "table");
	BOOST_TEST(back.language == "ru");
	BOOST_TEST((back.documents == header.documents));
	BOOST_TEST((back.not_recorded == header.not_recorded));
	gs::recording::cursor frames(*recording);
	const gs::recorded_frame* frame = frames.next();
	BOOST_REQUIRE((frame && frame->actions));
	BOOST_TEST(frame->actions->id("Leave") == 1u);
	BOOST_TEST((frame->actions->find(1)->bindings == bindings()->find(1)->bindings));
	BOOST_TEST(recording->end_reason() == "done");
	BOOST_TEST(gs::recording_differences(back, header).empty());

	gs::recording_header without_language = header;
	without_language.language.clear();
	std::string old_text;
	gs::recording_writer old_writer(into(old_text));
	BOOST_TEST(old_writer.begin(without_language) == "");
	BOOST_TEST(old_writer.add({ .dt = 0.1f, .actions = bindings() }) == "");
	BOOST_TEST(old_writer.end("done") == "");
	BOOST_TEST(old_text.find("\"language\"") == std::string::npos);
	BOOST_TEST(read(old_text)->header().language.empty());

	gs::recording_header here = header;
	here.build = "msvc";
	here.level_hash = "2";
	here.modules = { { "game", "bb" }, { "extra", "cc" } };
	BOOST_TEST(gs::recording_differences(back, here).size() == 4u);
}

BOOST_AUTO_TEST_CASE(FramesWithoutAChange_HoldTheirTimeAlone_AndItIsExact)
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
	BOOST_TEST(text.find("\"f\"") == std::string::npos);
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
	constexpr std::uint64_t limit = 6000;
	std::string text;
	host first;
	{
		gs::input_recorder tape(first.mgr, first.router, { .set = "level", .header = {}, .check_every = 5, .max_bytes = limit }, into(text));
		for (int i = 0; i < 1000 && tape.recording(); ++i) first.frame(0.01f, &tape);
		BOOST_TEST(!tape.recording());
		BOOST_TEST(tape.error() == "");
	}
	// The reader takes what the writer made under the same limit.
	BOOST_TEST(text.size() <= limit);
	std::string error;
	const auto recording = gs::recording::read(text, error, limit);
	BOOST_REQUIRE_MESSAGE(recording, error);
	BOOST_TEST(recording->end_reason().find("size limit") != std::string::npos);
	host second;
	BOOST_TEST((replay(second, recording).status == gs::replay_status::matched));
}

BOOST_AUTO_TEST_CASE(ALineThatDoesNotFit_IsNotWritten_AndTheFileStaysGood)
{
	std::string text;
	gs::recording_writer writer(into(text), 300);
	BOOST_TEST(writer.begin({}) == "");
	std::string error;
	for (int i = 0; i < 100 && error.empty(); ++i) {
		error = writer.add({ .dt = 0.5f });
	}
	BOOST_TEST(error.find("size limit") != std::string::npos);
	BOOST_TEST(text.size() <= 300u);
	BOOST_TEST(gs::recording::read(text, error, 300) != nullptr, error);
}

BOOST_AUTO_TEST_CASE(WhatTheReaderWouldRefuse_IsNotWritten)
{
	std::string text;
	gs::recording_writer window(into(text));
	window.begin({});
	const std::size_t header = text.size();
	BOOST_TEST(window.add({ .dt = 0.5f, .window = { 20000, 10 } }) != "");
	gs::recording_writer rect([](std::string_view) { return std::string{}; });
	BOOST_TEST(rect.add({ .dt = 0.5f, .feed = { .from = inp::input_feed::source::binding, .rect = { 5, 0, 1, 1 } } }) != "");
	BOOST_TEST(rect.add({ .dt = 0.5f }) != "");
	BOOST_TEST(text.size() == header);
}

BOOST_AUTO_TEST_CASE(ARecordingEndedInTheMiddleOfAFrame_HasNoCheckOfIt)
{
	std::string text;
	host game;
	auto tape = recorder_of(game, text);
	game.crash_in_a_frame(0.01f, *tape);
	tape->finish("stopped from inside");
	const auto recording = read(text);
	BOOST_TEST(recording->frames() == 1u);
	BOOST_TEST(!recording->last_check().has_value());
	BOOST_TEST(recording->end_reason() == "stopped from inside");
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
