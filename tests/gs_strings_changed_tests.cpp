#include <boost/test/unit_test.hpp>
#include "test_module_env.hpp"

#include <snk/application/app_frame_stage.h>
#include <snk/config/cfg_variables.h>
#include <snk/ecs/ecs_bus.hpp>
#include <snk/ecs/ecs_bus_context.hpp>
#include <snk/game/gs_engine_frame_stages.h>
#include <snk/game/gs_game_module.h>
#include <snk/game/gs_input_recording.h>
#include <snk/game/gs_input_replay.h>
#include <snk/input/inp_ecs_input_manager.h>
#include <snk/input/inp_input_router.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/scn_event_subscriptions.h>
#include <snk/scene/scn_localization.h>
#include <snk/scene/scn_scene_layer.h>

#include <algorithm>
#include <chrono>
#include <string>
#include <vector>

// loc::strings_changed reaches every world through the update stage, and a game module reads the strings (#1965).

namespace {

std::vector<std::string> g_module_heard;

class strings_game_module final : public gs::game_module {
public:
	std::string_view name() const override { return "strings_game"; }
	std::vector<std::string_view> depends_on() const override { return {}; }

protected:
	void register_content(scn::scene_layer&, ds::app_data_storage& data) override
	{
		auto& context = data.require<gs::module_context>();
		context.subscribe<loc::strings_changed>({}, [&context](ecs::bus_context&, const ecs::envelope<loc::strings_changed>& e) {
			std::string play;
			context.localization().format(play, "play");
			g_module_heard.push_back(std::string{ e.payload.language } + ":" + play);
		});
	}
};

struct strings_fixture : test_util::module_env {
	strings_fixture()
	{
		loc::open_language_setting();
		g_module_heard.clear();
		root.attach(test_util::borrowed(tasks));
		put_table("ui.en.strings.desc", "en", "Play");
		put_table("ui.ru.strings.desc", "ru", "Играть");
		const res::tag manifest = put("localization.desc", R"({ "__type": "localization_desc", "base": "en", "languages": [
			{ "code": "en", "name": "English", "tables": ["memory://t/ui.en.strings.desc"] },
			{ "code": "ru", "name": "Русский", "tables": ["memory://t/ui.ru.strings.desc"] } ] })");
		root.construct<loc::localization>(*rs, manifest, "en");
		gs::register_scene_frame_stages(stages);
	}

	~strings_fixture()
	{
		cfg::clear_layer_value(cfg::value_layer::user, loc::k_language_setting);
		cfg::set_variable(loc::k_language_setting, "");
		cfg::clear_layer_value(cfg::value_layer::cli, loc::k_language_setting);
	}

	void put_table(std::string_view name, std::string_view language, std::string_view play)
	{
		std::string text = R"({ "__type": "string_table_desc", "language": ")";
		text.append(language).append(R"(", "strings": { "play": ")").append(play).append(R"(" } })");
		put(name, text);
	}

	loc::localization& strings() { return root.require<loc::localization>(); }

	void frames(int count)
	{
		app::stage_context frame{ root, std::chrono::duration<float>(0.001f) };
		for (int i = 0; i < count; ++i) {
			stages.run(frame);
			pump();
		}
	}

	void add_world(std::string_view set_name, std::string_view world)
	{
		scn::scene_layer* layer = contexts().game_layer();
		auto* found = contexts().find_set(set_name);
		auto& set = found ? *found : contexts().create_set(set_name, layer);
		set.add_systems(set.create_context(world, set.acquire_free_id()), {}, layer->systems());
	}

	// What the update stage asks of a run that is recorded or replayed.
	inp::input_router& drive_router()
	{
		if (!root.has_value<inp::input_router>()) {
			root.construct<inp::input_router>(std::make_shared<inp::ecs_input_manager>());
			root.construct<gs::input_tape_slot>();
		}
		return root.require<inp::input_router>();
	}

	void drive(std::shared_ptr<gs::input_tape> tape)
	{
		static_cast<void>(drive_router());
		root.require<gs::input_tape_slot>().tape = std::move(tape);
	}

	// One frame of the update stage; `loads` lets what is loading go on after it.
	void frame(bool loads)
	{
		app::stage_context now{ root, std::chrono::duration<float>(0.01f) };
		stages.run(now);
		if (loads) pump();
	}

	app::frame_stage_registry stages;
};

}

BOOST_FIXTURE_TEST_SUITE(GsStringsChangedTests, strings_fixture)

BOOST_AUTO_TEST_CASE(EveryWorldOfEverySetHearsAChangeOnce)
{
	add_world("watch_a", "one");
	add_world("watch_a", "two");
	add_world("watch_b", "three");
	std::vector<std::string> heard;
	ecs::connection subscription = contexts().game_layer()->subscriptions().subscribe<loc::strings_changed>({},
		[&heard](ecs::bus_context& context, const ecs::envelope<loc::strings_changed>&) {
			heard.push_back(std::string{ context.set() } + "/" + std::string{ context.world() });
		});

	frames(8);
	std::ranges::sort(heard);
	BOOST_TEST((heard == std::vector<std::string>{ "watch_a/one", "watch_a/two", "watch_b/three" }));

	heard.clear();
	BOOST_REQUIRE(strings().set_language("ru"));
	frames(8);
	BOOST_TEST(heard.size() == 3u);
	subscription.disconnect();
}

BOOST_AUTO_TEST_CASE(AModuleReadsAString_ChangesTheLanguageAndHearsIt)
{
	loader.load(std::make_unique<strings_game_module>(), root);
	add_world("watch", "w");
	frames(8);
	BOOST_TEST((g_module_heard == std::vector<std::string>{ "en:Play" }));

	BOOST_REQUIRE(strings().set_language("ru"));
	frames(8);
	BOOST_TEST((g_module_heard == std::vector<std::string>{ "en:Play", "ru:Играть" }));
	loader.unload("strings_game", root);
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_AUTO_TEST_SUITE(GsStringsReplayTests)

// The worlds of a recording do not run while it waits to start, so a replay would not get what they were told then.
BOOST_AUTO_TEST_CASE(AChangeThatComesWhileARecordingWaitsToStart_DoesNotReachItsWorlds)
{
	strings_fixture recorded;
	recorded.add_world("level", "w");
	recorded.frames(8);
	int heard = 0;
	ecs::connection subscription = recorded.contexts().game_layer()->subscriptions().subscribe<loc::strings_changed>({},
		[&heard](ecs::bus_context&, const ecs::envelope<loc::strings_changed>&) { ++heard; });
	std::string text;
	auto recorder = std::make_shared<gs::input_recorder>(recorded.contexts(), recorded.drive_router(),
		gs::input_recorder::options{ .set = "level", .header = {}, .check_every = 0,
			.unfinished = [&recorded] { return recorded.rs->pending_loads(); }, .strings = &recorded.strings() },
		[&text](std::string_view lines) {
			text += lines;
			return std::string{};
		});
	BOOST_REQUIRE(recorded.strings().set_language("ru"));
	recorded.drive(recorder);
	for (int i = 0; i < 12; ++i) recorded.frame(i > 3);
	BOOST_TEST(recorder->frames() > 0u);
	BOOST_TEST(heard == 0);
	recorder->finish("done");
	recorded.drive(nullptr);
	subscription.disconnect();
}

// The recorder, the localization and the worlds as the update stage orders them.
BOOST_AUTO_TEST_CASE(AReplayHandsTheChangeToTheWorldsInTheRecordedFrame_FastAndSlow)
{
	std::string text;
	{
		strings_fixture recorded;
		recorded.add_world("level", "w");
		recorded.frames(8);
		auto recorder = std::make_shared<gs::input_recorder>(recorded.contexts(), recorded.drive_router(),
			gs::input_recorder::options{ .set = "level", .header = {}, .check_every = 0,
				.unfinished = [&recorded] { return recorded.rs->pending_loads(); } },
			[&text](std::string_view lines) {
				text += lines;
				return std::string{};
			});
		recorded.drive(recorder);
		for (int i = 0; i < 20; ++i) {
			if (i == 2) BOOST_REQUIRE(recorded.strings().set_language("ru"));
			recorded.frame(i > 8);
		}
		recorder->finish("done");
		recorded.drive(nullptr);
	}
	std::string error;
	const std::shared_ptr<const gs::recording> recording = gs::recording::read(text, error);
	BOOST_REQUIRE_MESSAGE(recording, error);
	std::optional<std::uint64_t> marked;
	gs::recording::cursor walk(*recording);
	for (std::uint64_t index = 0; const gs::recorded_frame* next = walk.next(); ++index) {
		if (next->strings && *next->strings == "ru") marked = index;
	}
	BOOST_REQUIRE(marked.has_value());

	for (const int every : { 1, 7 }) {
		strings_fixture replayed;
		replayed.add_world("level", "w");
		replayed.frames(8);
		auto replayer = std::make_shared<gs::input_replayer>(replayed.contexts(), replayed.drive_router(), recording,
			gs::input_replayer::options{ .set = "level", .unfinished = [&replayed] { return replayed.rs->pending_loads(); },
				.strings = &replayed.strings() });
		std::optional<std::uint64_t> heard;
		ecs::connection subscription = replayed.contexts().game_layer()->subscriptions().subscribe<loc::strings_changed>({},
			[&](ecs::bus_context&, const ecs::envelope<loc::strings_changed>& e) {
				if (std::string_view(e.payload.language) == "ru") heard = replayer->report().frames;
			});
		replayed.drive(replayer);
		for (int i = 0; i < 400 && replayer->report().status == gs::replay_status::running; ++i) {
			if (replayer->report().frames == 2 && replayed.strings().language() == "en") replayed.strings().set_language("ru");
			replayed.frame(i % every == 0);
		}
		BOOST_TEST_CONTEXT("the tables load every " << every << " frames") {
			BOOST_CHECK_MESSAGE(replayer->report().status != gs::replay_status::diverged, replayer->report().message);
			BOOST_REQUIRE(heard.has_value());
			BOOST_CHECK_EQUAL(*heard, *marked);
		}
		replayed.drive(nullptr);
		subscription.disconnect();
	}
}

BOOST_AUTO_TEST_SUITE_END()
