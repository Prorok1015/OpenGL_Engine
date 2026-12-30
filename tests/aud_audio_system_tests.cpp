#include <boost/test/unit_test.hpp>
#include "aud_test_card.hpp"
#include "aud_test_ear.hpp"
#include "aud_test_wav.hpp"
#include "heap_allocation_counter.hpp"
#include "test_scene_env.hpp"
#include <snk/audio/aud_audio.h>
#include <snk/audio/aud_audio_source.h>
#include <snk/audio/aud_audio_system.h>
#include <snk/audio/aud_command_queue.h>
#include <snk/audio/aud_device_output.h>
#include <snk/audio/aud_sound_resource.h>
#include <snk/application/app_deterministic_time.h>
#include <snk/application/app_frame_stage.h>
#include <snk/common/ds/ds_store.hpp>
#include <snk/common/logger/engine_log_sinks.h>
#include <snk/config/cfg_variables.h>
#include <snk/desc/desc_describe_ops.h>
#include <snk/ecs/ecs_random.hpp>
#include <snk/ecs/ecs_system.h>
#include <snk/game/gs_audio_frame_stage.h>
#include <snk/game/gs_audio_settings.h>
#include <snk/game/gs_first_picture.h>
#include <snk/game/gs_game_settings_registry.h>
#include <snk/game/gs_input_replay.h>
#include <snk/game/gs_settings.h>
#include <snk/input/inp_input_system.h>
#include <snk/render/rnd_frame_context.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_scene_switch.h>
#include <snk/scene/level/scn_world_snapshot.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_component_schema.h>
#include <boost/describe.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

// Sounds of the worlds (EPIC-75 sections 5 to 8, #1972), heard through the buffer the mixer renders into. Each sound holds one
// constant level, so what is heard tells which sounds play.

namespace {

// A game that draws lots and plays sounds, and keeps what aud::play gave it.
struct gambler
{
	int luck = 0;
	std::uint64_t voice = 0;
};
BOOST_DESCRIBE_STRUCT(gambler, (), (luck, voice))

void gamble(entt::registry& reg)
{
	if (reg.view<gambler>().empty()) reg.emplace<gambler>(reg.create());
	auto& me = reg.get<gambler>(reg.view<gambler>().front());
	me.luck = me.luck * 31 % 100'003 + reg.ctx().get<ecs::rng>().next_int(1, 6);
	if (me.luck % 2 == 0) me.voice = aud::play(reg, test_util::ram_res_env::tag_of("varied.sound.desc")).value;
	if (me.luck % 5 == 0) aud::stop(reg, { me.voice });
	if (me.luck % 7 == 0) aud::play_music(reg, test_util::ram_res_env::tag_of(me.luck % 2 == 0 ? "hum.sound.desc" : "varied.sound.desc"));
}

constexpr float k_frame = 0.02f;
constexpr float k_quiet = 0.001f;

bool near(float heard, float expected) { return std::abs(heard - expected) < 0.01f; }

using test_util::ear;
using test_util::k_stair;
using test_util::stairs;
using test_util::wav_of;

std::vector<std::byte> fixture_file(std::string_view name)
{
	const auto path = std::filesystem::path(SNK_REPO_ROOT_DIR) / "tests/data/audio" / name;
	std::ifstream file(path, std::ios::binary);
	BOOST_REQUIRE_MESSAGE(file.good(), "no fixture " << path.string());
	std::vector<std::byte> out;
	for (std::istreambuf_iterator<char> it(file), end; it != end; ++it) out.push_back(static_cast<std::byte>(*it));
	return out;
}

// One page of its sound is broken. The headers, which fill the first 3356 of its 4638 bytes, are whole: without them it would not load.
std::vector<std::byte> torn_ogg()
{
	auto file = fixture_file("tone_mono.ogg");
	file[file.size() - 500] ^= std::byte{ 0xFF };
	return file;
}

struct log_capture
{
	log_capture()
	{
		sink = engine::add_log_sink([this](std::string_view category, engine::log_level level, std::string_view message) {
			if (level < engine::log_level::warn || category != "audio") return;
			std::lock_guard lock(mutex);
			lines.emplace_back(message);
		});
	}

	std::size_t count(std::string_view part) const
	{
		std::lock_guard lock(mutex);
		return static_cast<std::size_t>(std::ranges::count_if(lines, [part](const std::string& line) { return line.find(part) != std::string::npos; }));
	}

	mutable std::mutex mutex;
	std::vector<std::string> lines;
	engine::log_sink_handle sink; // last: removed first
};

struct audio_env : test_util::scene_env
{
	audio_env()
		: hot(std::make_shared<scn::hot_reload_manager>(*assembler, *rs))
		, mgr(std::make_unique<scn::context_manager>(*rs, *assembler, systems, hot))
	{
		aud::register_sound_descs(*descs);
		aud::register_sound_support(*rs, *descs);
		audio = std::make_unique<aud::audio_system>(*rs, tasks);
		audio->set_output(std::make_unique<ear>(heard));

		sound("step", "short", 0.5f, 0.1f);
		sound("hum", "hum", 0.25f, 1.f, R"("loop":true)");
	}

	~audio_env()
	{
		audio.reset();
		mgr.reset();
		aud::unregister_sound_support(*rs);
		aud::unregister_sound_descs(*descs);
	}

	// `name`.sound.desc of the file `file`.wav.
	res::tag sound(std::string_view name, std::string_view file, float level, float seconds, std::string_view fields = {})
	{
		rs->store(tag_of(std::format("{}.wav", file)), wav_of(level, seconds));
		return put(std::format("{}.sound.desc", name), std::format(R"({{"__type":"sound_desc","__version":1,"clips":["memory://t/{}.wav"]{}{}}})",
			file, fields.empty() ? "" : ",", fields));
	}
	static res::tag named(std::string_view name) { return tag_of(std::format("{}.sound.desc", name)); }

	scn::context_set& play_set() { return mgr->create_set("play"); }

	entt::registry& world(std::string_view name = "w", std::string_view set = "play")
	{
		mgr->create_set(set);
		if (auto* there = mgr->find(set, name)) return there->state();
		return mgr->create_context(set, name, scn::context_kind::runtime).state();
	}

	entt::entity source(entt::registry& reg, const res::tag& tag)
	{
		const entt::entity e = reg.create();
		reg.emplace<aud::audio_source>(e, aud::audio_source{ .sound = tag });
		return e;
	}

	// What is heard at the end of the last frame.
	float frames(int count = 1, float seconds = k_frame)
	{
		for (int i = 0; i < count; ++i) {
			mgr->update(std::chrono::duration<float>(seconds));
			pump();
			heard = 0.f;
			frame.run(*mgr, audio.get(), seconds, picture);
		}
		return heard;
	}
	// Enough for the load, the decoding and the start, less than the 0.1 s of a short sound.
	float settle() { return frames(4); }

	std::size_t voices() const { return audio->stats().voices; }

	// `name`.wav as the sounds share it; expired once none of them is loaded.
	std::weak_ptr<const aud::clip_resource> loaded_file(std::string_view name)
	{
		return std::shared_ptr<const aud::clip_resource>(rs->require<aud::clip_resource>(tag_of(std::format("{}.wav", name))).get());
	}

	// One short sound after another, each in a file of its own and heard to its end.
	void play_in_turn(entt::registry& reg, std::string_view prefix, int count)
	{
		for (int i = 0; i < count; ++i) {
			const std::string name = std::format("{}{}", prefix, i);
			aud::play(reg, sound(name, name, 0.1f, 0.1f));
			settle();
			frames(10);
		}
	}
	static std::size_t file_bytes(float seconds) { return wav_of(0.1f, seconds).size(); }

	// A music of stairs(); stair() is the one heard at the end of the last frame, counted from 1.
	res::tag climb(std::string_view name, std::string_view load)
	{
		rs->store(tag_of("climb.wav"), stairs());
		return put(std::format("{}.sound.desc", name),
			std::format(R"({{"__type":"sound_desc","__version":1,"clips":["memory://t/climb.wav"],"loop":true,"load":"{}"}})", load));
	}
	long stair() const { return std::lround(heard / k_stair); }

	std::shared_ptr<scn::hot_reload_manager> hot;
	ecs::system_factory systems;
	std::unique_ptr<scn::context_manager> mgr;
	std::unique_ptr<aud::audio_system> audio;
	gs::audio_frame frame;
	const gs::first_picture* picture = nullptr;
	float heard = 0.f;
};

}

BOOST_FIXTURE_TEST_SUITE(AudAudioSystem, audio_env)

BOOST_AUTO_TEST_CASE(AShortSound_IsHeardOnce_AndItsVoiceGoes)
{
	entt::registry& w = world();
	BOOST_TEST(static_cast<bool>(aud::play(w, named("step"))));
	BOOST_TEST(near(settle(), 0.5f));
	BOOST_TEST(voices() == 1u);
	BOOST_TEST(frames(10) == 0.f);
	BOOST_TEST(voices() == 0u);
}

BOOST_AUTO_TEST_CASE(ThePlayParameters_MultiplyTheSoundsOwn)
{
	entt::registry& w = world();
	sound("half", "half", 0.5f, 1.f, R"("volume":0.5)");
	aud::play(w, named("half"), { .volume = 0.5f });
	BOOST_TEST(near(settle(), 0.125f));
	BOOST_TEST(!aud::play(w, named("half"), { .volume = std::numeric_limits<float>::quiet_NaN() }));
}

BOOST_AUTO_TEST_CASE(APreloadedSound_IsHeardInTheFrameItIsAskedFor)
{
	entt::registry& w = world();
	BOOST_TEST(aud::preload(w, named("hum")));
	BOOST_TEST(settle() == 0.f);
	aud::play(w, named("hum"));
	BOOST_TEST(near(frames(1), 0.25f));
}

BOOST_AUTO_TEST_CASE(StopEndsTheSound_WithItsFade_AlsoOneThatDidNotStartYet)
{
	entt::registry& w = world();
	const aud::voice_id hum = aud::play(w, named("hum"));
	settle();
	BOOST_TEST(aud::stop(w, hum, 0.1f));
	const float fading = frames(2);
	BOOST_TEST(fading > k_quiet);
	BOOST_TEST(fading < 0.25f);
	BOOST_TEST(frames(6) == 0.f);

	const aud::voice_id early = aud::play(w, named("hum"));
	BOOST_TEST((early != hum));
	aud::stop(w, early);
	BOOST_TEST(settle() == 0.f);
	BOOST_TEST(voices() == 0u);
	BOOST_TEST(!aud::stop(w, aud::voice_id{}));
}

BOOST_AUTO_TEST_CASE(NothingSoundsInEdit_InAPreview_AndInAWorldOfNoSet)
{
	log_capture logs;
	entt::registry& w = world();
	source(w, named("hum"));
	play_set().set_mode(ecs::run_mode::edit);
	for (int i = 0; i < 3; ++i) BOOST_TEST(!aud::play(w, named("hum")));
	BOOST_TEST(!aud::preload(w, named("hum")));
	entt::registry& preview = mgr->create_preview("memory://t/any.desc", "p").state();
	source(preview, named("hum"));
	BOOST_TEST(!aud::play(preview, named("hum")));
	BOOST_TEST(settle() == 0.f);
	BOOST_TEST(audio->stats().sources == 0u);
	BOOST_TEST(logs.count("the set 'play' plays no sound here") == 1u);

	entt::registry alone;
	BOOST_TEST(!aud::play(alone, named("hum")));
}

BOOST_AUTO_TEST_CASE(PlayAndThenEdit_EndsEverySound)
{
	entt::registry& w = world();
	aud::play(w, named("hum"));
	source(w, named("hum"));
	settle();
	BOOST_TEST(voices() == 2u);
	play_set().set_mode(ecs::run_mode::edit);
	BOOST_TEST(frames(2) == 0.f);
	BOOST_TEST(voices() == 0u);
}

BOOST_AUTO_TEST_CASE(InPauseAndStep_SoundsStand_AndGoOnWhereTheyWere)
{
	entt::registry& w = world();
	aud::play(w, named("step"));
	settle();
	play_set().set_mode(ecs::run_mode::pause);
	BOOST_TEST(frames(20) == 0.f);
	BOOST_TEST(audio->stats().held == 1u);
	play_set().step(3);
	BOOST_TEST(frames(3) == 0.f);
	BOOST_TEST(voices() == 1u);
	play_set().set_mode(ecs::run_mode::play);
	BOOST_TEST(near(frames(1), 0.5f));
	BOOST_TEST(frames(10) == 0.f);
	BOOST_TEST(voices() == 0u);
}

BOOST_AUTO_TEST_CASE(ASoundAskedForInPause_WaitsForTheResume)
{
	entt::registry& w = world();
	play_set().set_mode(ecs::run_mode::pause);
	BOOST_TEST(static_cast<bool>(aud::play(w, named("step"))));
	BOOST_TEST(frames(40) == 0.f);
	play_set().set_mode(ecs::run_mode::play);
	BOOST_TEST(near(frames(1), 0.5f));
}

BOOST_AUTO_TEST_CASE(ATimeScaleOfZero_StopsEffectsAndVoices_NotTheInterface_NorAnUnscaledWorld)
{
	entt::registry& w = world();
	world("menu");
	mgr->find("play", "menu")->set_time_mode(scn::world_time_scale::unscaled);
	sound("talk", "talk", 0.0625f, 1.f, R"("loop":true,"category":"voice")");
	sound("click", "click", 0.125f, 1.f, R"("loop":true,"category":"ui")");
	aud::play(w, named("hum"));
	aud::play(w, named("talk"));
	aud::play(w, named("click"));
	BOOST_TEST(near(settle(), 0.4375f));

	play_set().set_time_scale(0.f);
	BOOST_TEST(near(frames(2), 0.125f));
	BOOST_TEST(audio->stats().held == 2u);
	aud::play(world("menu"), named("hum"));
	BOOST_TEST(near(frames(2), 0.375f));
	play_set().set_time_scale(0.5f);
	BOOST_TEST(near(frames(2), 0.6875f));
}

BOOST_AUTO_TEST_CASE(AnotherLevel_EndsTheSoundsOfTheOldOne)
{
	const res::tag next = put("next.desc", R"({"__type":"level_desc","name":"next","worlds":[{"__type":"world_desc","name":"n","systems":[]}]})");
	entt::registry& w = world();
	aud::play(w, named("hum"));
	source(w, named("hum"));
	settle();
	BOOST_TEST(voices() == 2u);
	BOOST_REQUIRE(scn::request_level(w, next));
	BOOST_TEST(settle() == 0.f);
	BOOST_REQUIRE(play_set().has("n"));
	BOOST_TEST(voices() == 0u);
	aud::play(play_set().get("n").state(), named("hum"));
	BOOST_TEST(near(settle(), 0.25f));
}

BOOST_AUTO_TEST_CASE(ASetThatGoes_TakesItsSounds_AndLeavesThoseOfTheOthers)
{
	aud::play(world(), named("hum"));
	aud::play(world("w", "other"), named("hum"));
	BOOST_TEST(near(settle(), 0.5f));
	mgr->destroy_set("play");
	BOOST_TEST(near(frames(2), 0.25f));
	// Play started again: another set under the same name.
	aud::play(world(), named("hum"));
	BOOST_TEST(near(frames(2), 0.5f));
}

BOOST_AUTO_TEST_CASE(ASource_SoundsWhileItsEntityLives_AndTheNextEntityOfItsIndexIsAnother)
{
	entt::registry& w = world();
	sound("once", "once", 0.5f, 1.f);
	const entt::entity first = source(w, named("once"));
	BOOST_TEST(near(settle(), 0.5f));
	w.destroy(first);
	const entt::entity second = source(w, named("once"));
	BOOST_TEST_REQUIRE((entt::to_entity(first) == entt::to_entity(second)));
	BOOST_TEST_REQUIRE((first != second));
	BOOST_TEST(near(frames(2), 0.5f));
	BOOST_TEST(voices() == 1u);
	BOOST_TEST(audio->stats().sources == 1u);
	w.remove<aud::audio_source>(second);
	BOOST_TEST(frames(2) == 0.f);
	BOOST_TEST(voices() == 0u);
	BOOST_TEST(audio->stats().sources == 0u);
}

BOOST_AUTO_TEST_CASE(ASourceWithoutALoop_PlaysOnce_AndAgainWhenSwitchedOffAndOn)
{
	entt::registry& w = world();
	const entt::entity e = source(w, named("step"));
	BOOST_TEST(near(settle(), 0.5f));
	BOOST_TEST(frames(20) == 0.f);
	w.get<aud::audio_source>(e).playing = false;
	BOOST_TEST(frames(1) == 0.f);
	w.get<aud::audio_source>(e).playing = true;
	BOOST_TEST(near(frames(1), 0.5f));
}

BOOST_AUTO_TEST_CASE(ASourceWithAnotherSoundOrVolume_ChangesWhileItPlays)
{
	entt::registry& w = world();
	sound("wind", "wind", 0.125f, 1.f, R"("loop":true)");
	const entt::entity e = source(w, named("hum"));
	settle();
	w.get<aud::audio_source>(e).volume = 0.5f;
	BOOST_TEST(near(frames(3), 0.125f));
	BOOST_TEST(voices() == 1u);
	w.get<aud::audio_source>(e).sound = named("wind");
	w.get<aud::audio_source>(e).volume = 1.f;
	frames(1);
	BOOST_TEST(voices() == 0u);
	BOOST_TEST(heard < 0.125f);
	BOOST_TEST(near(settle(), 0.125f));
	BOOST_TEST(voices() == 1u);
	w.get<aud::audio_source>(e).sound = res::tag{};
	BOOST_TEST(frames(2) == 0.f);
}

BOOST_AUTO_TEST_CASE(ASourceComesFromItsDesc_AndASnapshotOfTheWorldKeepsIt)
{
	scn::component_catalog catalog;
	scn::register_engine_components(catalog);
	const auto prefab = load<scn::prefab_desc>(put("torch.desc", R"({"__type":"prefab_desc","__version":5,"children":[
		{"__id":"00000000000000a1","name":"torch","components":{"sound":{"__type":"audio_source_desc","sound":"memory://t/hum.sound.desc","volume":0.5}}}]})"));
	BOOST_REQUIRE(prefab);
	scn::world_context from{ 1, "main" };
	assembler->spawn_from_desc(from.state(), from.state().create(), *prefab, "torch");
	BOOST_TEST_REQUIRE(from.state().view<aud::audio_source>().size() == 1u);

	scn::snapshot_report report;
	const boost::json::object snapshot = scn::capture_world(from, catalog, *descs, report);
	scn::world_context to{ 2, "main" };
	desc::read_context context;
	context.system = descs.get();
	BOOST_REQUIRE(scn::restore_world(to, snapshot, catalog, context, report));
	const auto restored = to.state().view<aud::audio_source>();
	BOOST_TEST_REQUIRE(restored.size() == 1u);
	const auto& kept = restored.get<aud::audio_source>(restored.front());
	BOOST_TEST(kept.sound.view() == "memory://t/hum.sound.desc");
	BOOST_TEST(kept.playing);
	BOOST_TEST(kept.volume == 0.5f);
}

BOOST_AUTO_TEST_CASE(PastSixtyFourVoices_TheOldestShortOneEnds_WithOneWarning)
{
	log_capture logs;
	entt::registry& w = world();
	sound("long", "long", 0.001f, 1.f, R"("max_instances":64)");
	aud::play(w, named("hum"));
	settle();
	for (int i = 0; i < 80; ++i) aud::play(w, named("long"));
	settle();
	BOOST_TEST(voices() == aud::audio_system::k_max_voices);
	BOOST_TEST(heard > 0.25f);
	BOOST_TEST(logs.count("set 'play': no free voice, 64 sounds play, 1 of them loops") == 1u);
}

BOOST_AUTO_TEST_CASE(MoreLoopedSourcesThanPlaces_DoNotTakeTurns_AndLeavePlacesForShortSounds)
{
	log_capture logs;
	entt::registry& w = world();
	for (const char* name : { "fire", "lamp" }) sound(name, name, 0.001f, 0.1f, R"("loop":true,"max_instances":64)");
	std::vector<entt::entity> fires;
	for (int i = 0; i < 100; ++i) fires.push_back(source(w, named(i % 2 == 0 ? "fire" : "lamp")));
	settle();
	BOOST_TEST(voices() == aud::audio_system::k_max_loops);
	BOOST_TEST(near(frames(10), 0.048f));
	for (int i = 0; i < 20; ++i) aud::play(w, named("fire"));
	BOOST_TEST(near(settle(), 0.048f));
	BOOST_TEST(logs.count("set 'play': no free voice, 48 sounds play, 48 of them loops") == 1u);
	aud::play(w, named("step"));
	BOOST_TEST(near(settle(), 0.548f));

	// The sounds play() asked for take the places that come free as well.
	for (int i = 0; i < 80; ++i) w.destroy(fires[static_cast<std::size_t>(i)]);
	frames(10);
	BOOST_TEST(voices() == 40u);
}

BOOST_AUTO_TEST_CASE(OneMoreThanMaxInstances_EndsTheOldestOfThatSound)
{
	entt::registry& w = world();
	sound("pair", "pair", 0.1f, 1.f, R"("max_instances":2)");
	aud::play(w, named("hum"));
	for (int i = 0; i < 5; ++i) aud::play(w, named("pair"));
	settle();
	BOOST_TEST(voices() == 3u);
	BOOST_TEST(near(frames(1), 0.45f));
}

BOOST_AUTO_TEST_CASE(PastTheBudget_WhatDoesNotPlayGoesFirst_AndWhatDoesNotFitIsDecodedWhileItPlays)
{
	log_capture logs;
	entt::registry& w = world();
	// 0.5 s of mono sound: 48000 bytes.
	audio->set_pcm_budget(100'000);
	for (const char* name : { "a", "b", "c", "d" }) sound(name, name, 0.1f, 0.5f);
	aud::preload(w, named("a"));
	settle();
	aud::preload(w, named("b"));
	settle();
	BOOST_TEST(audio->stats().pcm_bytes == 96'000u);
	aud::play(w, named("b"));
	aud::play(w, named("c"));
	BOOST_TEST(near(settle(), 0.2f));
	BOOST_TEST(audio->stats().pcm_bytes == 96'000u);
	BOOST_TEST(logs.count("audio/pcm_budget_mb") == 0u);

	aud::play(w, named("d"));
	aud::play(w, named("d"));
	BOOST_TEST(near(settle(), 0.4f));
	BOOST_TEST(audio->stats().pcm_bytes == 96'000u);
	BOOST_TEST(audio->stats().streams == 2u);
	BOOST_TEST(logs.count("audio/pcm_budget_mb") == 1u);
	BOOST_TEST(frames(40) == 0.f);
	BOOST_TEST(voices() == 0u);
	aud::play(w, named("d"));
	BOOST_TEST(near(settle(), 0.1f));
	BOOST_TEST(audio->stats().streams == 0u);
}

// #2002
BOOST_AUTO_TEST_CASE(ManySoundsInTurn_StayWithinTheClipBudget_AndTheirFilesAreUnloaded)
{
	log_capture logs;
	entt::registry& w = world();
	const std::size_t one = file_bytes(0.1f);
	audio->set_clip_budget(3 * one);
	play_in_turn(w, "s", 1);
	BOOST_TEST(audio->stats().clip_bytes == one);
	const auto first = loaded_file("s0");
	BOOST_REQUIRE(!first.expired());
	for (int i = 0; i < 8; ++i) {
		play_in_turn(w, std::format("more{}_", i), 1);
		BOOST_TEST(audio->stats().clip_bytes <= 3 * one);
	}
	BOOST_TEST(audio->stats().clip_bytes == 3 * one);
	BOOST_TEST(audio->stats().pcm_bytes == 3 * 9'600u);
	BOOST_TEST(first.expired());
	BOOST_TEST(logs.count("audio/clip_budget_mb") == 0u);

	aud::play(w, named("s0"));
	BOOST_TEST(near(settle(), 0.1f));
}

BOOST_AUTO_TEST_CASE(APreloadedSound_OutlastsTheOthers_UntilItsFirstStart)
{
	log_capture logs;
	entt::registry& w = world();
	audio->set_clip_budget(3 * file_bytes(0.1f));
	aud::preload(w, sound("kept", "kept", 0.3f, 0.1f));
	settle();
	const auto file = loaded_file("kept");
	play_in_turn(w, "a", 5);
	BOOST_TEST(!file.expired());
	aud::play(w, named("kept"));
	BOOST_TEST(near(frames(1), 0.3f));
	frames(10);
	play_in_turn(w, "b", 3);
	BOOST_TEST(file.expired());
	BOOST_TEST(logs.count("was preloaded") == 0u);
}

BOOST_AUTO_TEST_CASE(PreloadsPastTheClipBudget_LoseTheOldest_WithOneWarning)
{
	log_capture logs;
	entt::registry& w = world();
	const std::size_t one = file_bytes(0.1f);
	audio->set_clip_budget(2 * one);
	for (const char* name : { "a", "b", "c", "d" }) {
		aud::preload(w, sound(name, name, 0.1f, 0.1f));
		settle();
	}
	BOOST_TEST(audio->stats().clip_bytes == 2 * one);
	BOOST_TEST(logs.count("was preloaded") == 1u);
	aud::play(w, named("d"));
	BOOST_TEST(near(frames(1), 0.1f));
}

BOOST_AUTO_TEST_CASE(TheSoundUnheardForLongest_GoesFirst_NotTheOneLoadedFirst)
{
	entt::registry& w = world();
	audio->set_clip_budget(3 * file_bytes(0.1f));
	for (const char* name : { "a", "b", "c" }) {
		aud::play(w, sound(name, name, 0.1f, 0.1f));
		settle();
		frames(10);
	}
	aud::play(w, named("a"));
	settle();
	frames(10);
	const auto a = loaded_file("a");
	const auto b = loaded_file("b");
	play_in_turn(w, "d", 1);
	BOOST_TEST(!a.expired());
	BOOST_TEST(b.expired());
}

BOOST_AUTO_TEST_CASE(APreloadOfALoadedSound_CountsAsItsUse)
{
	entt::registry& w = world();
	audio->set_clip_budget(2 * file_bytes(0.1f));
	aud::play(w, sound("played", "played", 0.1f, 0.1f));
	settle();
	frames(10);
	aud::preload(w, sound("other", "other", 0.1f, 0.1f));
	settle();
	aud::preload(w, named("played"));
	settle();
	const auto played = loaded_file("played");
	const auto other = loaded_file("other");
	aud::preload(w, sound("last", "last", 0.1f, 0.1f));
	settle();
	BOOST_TEST(!played.expired());
	BOOST_TEST(other.expired());
}

BOOST_AUTO_TEST_CASE(ASoundWhoseFileAnotherOneUses_DoesNotGoInVain)
{
	log_capture logs;
	entt::registry& w = world();
	audio->set_clip_budget(file_bytes(1.f));
	aud::play(w, named("hum"));
	settle();
	aud::preload(w, put("same.sound.desc", R"({"__type":"sound_desc","__version":1,"clips":["memory://t/hum.wav"]})"));
	settle();
	aud::preload(w, sound("own", "own", 0.1f, 0.1f));
	settle();
	BOOST_TEST(audio->stats().clip_bytes == file_bytes(1.f));
	BOOST_TEST(logs.count("own.sound.desc' was preloaded") == 1u);
	BOOST_TEST(logs.count("same.sound.desc' was preloaded") == 0u);
}

BOOST_AUTO_TEST_CASE(TwoSetsThatPreloadOneSound_KeepItEachForItself)
{
	entt::registry& first = world();
	entt::registry& second = world("w", "other");
	audio->set_clip_budget(3 * file_bytes(0.1f));
	const res::tag kept = sound("kept", "kept", 0.3f, 0.1f);
	aud::preload(first, kept);
	aud::preload(second, kept);
	settle();
	const auto file = loaded_file("kept");
	aud::play(second, kept);
	settle();
	frames(10);
	play_in_turn(first, "a", 4);
	BOOST_TEST(!file.expired());
	mgr->destroy_set("other");
	play_in_turn(first, "b", 4);
	BOOST_TEST(!file.expired());
	aud::play(first, kept);
	settle();
	frames(10);
	play_in_turn(first, "c", 4);
	BOOST_TEST(file.expired());
}

BOOST_AUTO_TEST_CASE(APreloadedMusic_IsLikeAnyOtherSound_OnceItHasStarted)
{
	log_capture logs;
	entt::registry& w = world();
	audio->set_clip_budget(3 * file_bytes(0.1f));
	aud::preload(w, sound("theme", "theme", 0.2f, 0.1f, R"("loop":true)"));
	settle();
	const auto file = loaded_file("theme");
	play_in_turn(w, "a", 4);
	BOOST_TEST(!file.expired());
	aud::play_music(w, named("theme"), 0.f);
	BOOST_TEST(near(settle(), 0.2f));
	aud::stop_music(w, 0.f);
	frames(5);
	play_in_turn(w, "b", 4);
	BOOST_TEST(file.expired());
	BOOST_TEST(logs.count("was preloaded") == 0u);
}

BOOST_AUTO_TEST_CASE(APreloadOfTheOldLevel_IsNotKeptInTheNext)
{
	const res::tag next = put("next.desc", R"({"__type":"level_desc","name":"next","worlds":[{"__type":"world_desc","name":"n","systems":[]}]})");
	entt::registry& w = world();
	audio->set_clip_budget(3 * file_bytes(0.1f));
	aud::preload(w, sound("kept", "kept", 0.3f, 0.1f));
	settle();
	const auto file = loaded_file("kept");
	BOOST_REQUIRE(!file.expired());
	BOOST_REQUIRE(scn::request_level(w, next));
	settle();
	BOOST_REQUIRE(play_set().has("n"));
	BOOST_TEST(!file.expired());
	play_in_turn(play_set().get("n").state(), "a", 3);
	BOOST_TEST(file.expired());
}

BOOST_AUTO_TEST_CASE(SoundsInUse_StayWhateverTheClipBudget_WithOneWarning)
{
	log_capture logs;
	entt::registry& w = world();
	audio->set_clip_budget(1);
	sound("rain", "rain", 0.1f, 1.f, R"("loop":true)");
	const entt::entity rain = source(w, named("rain"));
	sound("told", "told", 0.05f, 3.f, R"("load":"stream","loop":true)");
	aud::play(w, named("told"));
	aud::play_music(w, sound("theme", "theme", 0.2f, 1.f, R"("loop":true)"), 0.f);
	BOOST_TEST(near(settle(), 0.35f));
	const auto of_source = loaded_file("rain");
	const auto of_stream = loaded_file("told");
	const auto of_music = loaded_file("theme");
	play_in_turn(w, "s", 3);
	BOOST_TEST(near(heard, 0.35f));
	BOOST_TEST(audio->stats().clip_bytes == 2 * file_bytes(1.f) + file_bytes(3.f));
	BOOST_TEST((!of_source.expired() && !of_stream.expired() && !of_music.expired()));
	BOOST_TEST(logs.count("audio/clip_budget_mb") == 1u);

	w.destroy(rain);
	aud::stop_music(w, 0.f);
	frames(5);
	BOOST_TEST((of_source.expired() && of_music.expired()));
	BOOST_TEST(audio->stats().clip_bytes == file_bytes(3.f));
}

BOOST_AUTO_TEST_CASE(ASoundLeftWhileItLoads_CountsToo_AndGoes)
{
	aud::play(world("w", "other"), named("hum"));
	settle();
	audio->set_clip_budget(1);
	aud::play(world(), sound("late", "late", 0.1f, 0.5f));
	mgr->update(std::chrono::duration<float>(k_frame));
	frame.run(*mgr, audio.get(), k_frame);
	BOOST_TEST_REQUIRE(audio->stats().waiting == 1u);
	mgr->destroy_set("play");
	settle();
	BOOST_TEST(audio->stats().clip_bytes == file_bytes(1.f));
	BOOST_TEST(loaded_file("late").expired());
}

BOOST_AUTO_TEST_CASE(ASoundThatWent_IsHeardAsItsFileIsNow)
{
	entt::registry& w = world();
	audio->set_clip_budget(1);
	aud::play(w, named("step"));
	settle();
	frames(10);
	BOOST_TEST_REQUIRE(audio->stats().clip_bytes == 0u);
	const res::tag file = tag_of("short.wav");
	rs->store(file, wav_of(0.125f, 0.1f));
	rs->signal_changed(file);
	aud::play(w, named("step"));
	BOOST_TEST(near(settle(), 0.125f));
}

BOOST_AUTO_TEST_CASE(WhatCannotFitAnyway_TakesNothingOut)
{
	entt::registry& w = world();
	audio->set_pcm_budget(100'000);
	for (const char* name : { "a", "b" }) sound(name, name, 0.1f, 0.5f);
	sound("big", "big", 0.1f, 1.f);
	aud::preload(w, named("a"));
	settle();
	aud::play(w, named("b"));
	settle();
	BOOST_TEST(audio->stats().pcm_bytes == 96'000u);
	aud::play(w, named("big"));
	settle();
	BOOST_TEST(audio->stats().pcm_bytes == 96'000u);
	BOOST_TEST(audio->stats().streams == 1u);
}

BOOST_AUTO_TEST_CASE(ALongSound_IsDecodedWhileItPlays_AShortOneIsNot_UnlessItsDescSaysOtherwise)
{
	entt::registry& w = world();
	// 2 MB is 21.8 s of mono sound.
	sound("long", "long", 0.25f, 23.f);
	sound("short", "short2", 0.25f, 20.f);
	sound("told", "told", 0.25f, 0.5f, R"("load":"stream","loop":true)");
	sound("kept", "kept", 0.125f, 23.f, R"("load":"memory")");
	aud::preload(w, named("long"));
	settle();
	BOOST_TEST(audio->stats().pcm_bytes == 0u);
	aud::play(w, named("long"));
	BOOST_TEST(near(settle(), 0.25f));
	BOOST_TEST(audio->stats().streams == 1u);
	aud::play(w, named("short"));
	BOOST_TEST(near(settle(), 0.5f));
	BOOST_TEST(audio->stats().streams == 1u);
	BOOST_TEST(audio->stats().pcm_bytes == 1'920'000u);
	aud::play(w, named("told"));
	BOOST_TEST(near(settle(), 0.75f));
	BOOST_TEST(audio->stats().streams == 2u);
	aud::play(w, named("kept"));
	BOOST_TEST(near(settle(), 0.875f));
	BOOST_TEST(audio->stats().streams == 2u);

	BOOST_TEST(near(frames(100), 0.875f));
	play_set().set_mode(ecs::run_mode::pause);
	BOOST_TEST(frames(50) == 0.f);
	play_set().set_mode(ecs::run_mode::play);
	BOOST_TEST(near(frames(1), 0.875f));
	BOOST_TEST(audio->stats().interruptions == 0u);
}

BOOST_AUTO_TEST_CASE(PastTheMostStreams_TheOldestShortOneEnds_ALoopDoesNot)
{
	log_capture logs;
	entt::registry& w = world();
	audio->set_max_streams(3);
	sound("round", "round", 0.01f, 0.5f, R"("load":"stream","loop":true)");
	sound("first", "first", 0.1f, 5.f, R"("load":"stream")");
	sound("second", "second", 0.2f, 5.f, R"("load":"stream")");
	for (int i = 0; i < 2; ++i) aud::play(w, named("round"));
	aud::play(w, named("first"));
	BOOST_TEST(near(settle(), 0.12f));
	BOOST_TEST(logs.count("audio/max_streams") == 0u);
	aud::play(w, named("second"));
	BOOST_TEST(near(settle(), 0.22f));
	BOOST_TEST(audio->stats().streams == 3u);
	BOOST_TEST(logs.count("audio/max_streams") == 1u);

	// A loop takes the place of a short one, and then no more of them get in; a sound in memory needs no stream.
	source(w, named("round"));
	const entt::entity waits = source(w, named("round"));
	source(w, named("hum"));
	BOOST_TEST(near(settle(), 0.28f));
	BOOST_TEST(audio->stats().streams == 3u);
	aud::play(w, named("first"));
	BOOST_TEST(near(settle(), 0.28f));
	BOOST_TEST(audio->stats().waiting == 0u);
	w.destroy(waits);
	BOOST_TEST(near(frames(2), 0.28f));
	BOOST_TEST(logs.count("audio/max_streams") == 1u);
}

BOOST_AUTO_TEST_CASE(ALoopWithoutAStream_GoesIntoMemory_OnceThereIsRoom)
{
	entt::registry& w = world();
	audio->set_max_streams(1);
	audio->set_pcm_budget(100'000);
	sound("told", "told", 0.01f, 3.f, R"("load":"stream","loop":true)");
	sound("block", "block", 0.1f, 1.f);
	sound("round", "round", 0.2f, 0.9f, R"("loop":true)");
	aud::play(w, named("told"));
	aud::play(w, named("block"));
	settle();
	source(w, named("round"));
	BOOST_TEST(near(settle(), 0.11f));
	BOOST_TEST(near(frames(60), 0.21f));
	BOOST_TEST(audio->stats().streams == 1u);
	BOOST_TEST(audio->stats().pcm_bytes == 86'400u);
}

BOOST_AUTO_TEST_CASE(SourcesPastTheirMostInstances_TakeNoStreamEvenForAFrame)
{
	entt::registry& w = world();
	audio->set_max_streams(3);
	sound("pair", "pair", 0.01f, 0.5f, R"("load":"stream","loop":true,"max_instances":2)");
	sound("speech", "speech", 0.1f, 2.f, R"("load":"stream")");
	aud::preload(w, named("pair"));
	aud::preload(w, named("speech"));
	settle();
	// The views of the worlds go through the entities from the last to the first.
	source(w, named("speech"));
	for (int i = 0; i < 6; ++i) source(w, named("pair"));
	BOOST_TEST(near(settle(), 0.12f));
}

BOOST_AUTO_TEST_CASE(SoundsThatStillLoad_KeepNoStreamFromOthers)
{
	entt::registry& w = world();
	sound("speech", "speech", 0.3f, 2.f, R"("load":"stream")");
	sound("music", "music", 0.1f, 2.f, R"("load":"stream")");
	aud::play(w, named("music"));
	settle();
	for (int i = 0; i < 12; ++i) {
		const std::string name = std::format("late{}", i);
		ram->hold(tag_of(std::format("{}.wav", name)));
		aud::play(w, put(std::format("{}.sound.desc", name),
			std::format(R"({{"__type":"sound_desc","__version":1,"clips":["memory://t/{}.wav"]}})", name)));
	}
	source(w, named("speech"));
	BOOST_TEST(near(settle(), 0.4f));
	BOOST_TEST(audio->stats().waiting == 12u);
	BOOST_TEST(audio->stats().streams == 2u);
}

BOOST_AUTO_TEST_CASE(AStreamThatGivesWay_IsHeardUntilTheOtherStarts)
{
	entt::registry& w = world();
	audio->set_max_streams(1);
	sound("first", "first", 0.1f, 5.f, R"("load":"stream")");
	sound("second", "second", 0.2f, 5.f, R"("load":"stream")");
	aud::play(w, named("first"));
	aud::preload(w, named("second"));
	BOOST_TEST(near(settle(), 0.1f));
	aud::play(w, named("second"));
	bool silent = false;
	for (int i = 0; i < 6; ++i) silent = frames(1) < 0.09f || silent;
	BOOST_TEST(!silent);
	BOOST_TEST(near(heard, 0.2f));
	BOOST_TEST(audio->stats().streams == 1u);
}

BOOST_AUTO_TEST_CASE(AVeryShortLoop_IsAlwaysInMemory)
{
	entt::registry& w = world();
	sound("buzz", "buzz", 0.1f, 0.05f, R"("load":"stream","loop":true)");
	aud::play(w, named("buzz"));
	BOOST_TEST(near(settle(), 0.1f));
	BOOST_TEST(audio->stats().streams == 0u);
	BOOST_TEST(audio->stats().pcm_bytes == 4'800u);
}

// With its own thread for the streams and pool threads for the short files, as in a game.
BOOST_AUTO_TEST_CASE(WithRealThreads_SoundsPlay_AndTheSystemGoesAtAnyMoment)
{
	sound("long", "long", 0.25f, 30.f);
	sound("round", "round", 0.125f, 3.f, R"("load":"stream","loop":true)");
	entt::registry& w = world();
	ds::task_system pool;
	for (int round = 0; round < 30; ++round) {
		audio = std::make_unique<aud::audio_system>(*rs, pool);
		audio->set_output(std::make_unique<ear>(heard));
		aud::play(w, named("long"));
		aud::play(w, named("round"));
		aud::play(w, named("hum"));
		// Some go while files are opened and decoded, a few once everything plays.
		frames(round % 10 == 9 ? 0 : round % 10);
		if (round % 10 != 9) continue;
		const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(30);
		while (audio->stats().voices < 3 && std::chrono::steady_clock::now() < limit) {
			// No time passes for the sounds: a short one that waits is not late.
			frames(1, 0.f);
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
		BOOST_TEST(audio->stats().voices == 3u);
		BOOST_TEST(audio->stats().streams == 2u);
		std::this_thread::sleep_for(std::chrono::milliseconds(50));
		BOOST_TEST(near(frames(2), 0.625f));
	}
	audio.reset();
}

BOOST_AUTO_TEST_CASE(SourcesThatWaitForTheirSound_HoldNoStream)
{
	entt::registry& w = world();
	audio->set_max_streams(4);
	sound("pair", "pair", 0.01f, 0.5f, R"("load":"stream","loop":true,"max_instances":2)");
	sound("other", "other", 0.1f, 0.5f, R"("load":"stream","loop":true)");
	for (int i = 0; i < 6; ++i) source(w, named("pair"));
	settle();
	aud::play(w, named("other"));
	BOOST_TEST(near(settle(), 0.12f));
	BOOST_TEST(audio->stats().streams == 3u);
}

BOOST_AUTO_TEST_CASE(ADamagedFileDecodedWhileItPlays_HasOneLineInTheLog)
{
	log_capture logs;
	entt::registry& w = world();
	rs->store(tag_of("torn.ogg"), torn_ogg());
	const res::tag torn = put("torn.sound.desc", R"({"__type":"sound_desc","__version":1,"clips":["memory://t/torn.ogg"],"load":"stream"})");
	for (int i = 0; i < 3; ++i) aud::play(w, torn);
	settle();
	BOOST_TEST(audio->stats().streams == 3u);
	frames(40);
	BOOST_TEST(voices() == 0u);
	BOOST_TEST(logs.count("torn.ogg' is damaged") == 1u);
}

BOOST_AUTO_TEST_CASE(NewMusicAfterTheOld_IsNotKeptOutByTheSourcesThatWait)
{
	entt::registry& w = world();
	sound("fire", "fire", 0.001f, 0.5f, R"("loop":true,"max_instances":64)");
	sound("night", "night", 0.125f, 1.f, R"("loop":true)");
	for (int i = 0; i < 60; ++i) source(w, named("fire"));
	const aud::voice_id old = aud::play(w, named("hum"));
	BOOST_TEST(near(settle(), 0.297f));
	aud::stop(w, old);
	aud::play(w, named("night"));
	BOOST_TEST(near(settle(), 0.172f));
	BOOST_TEST(voices() == aud::audio_system::k_max_loops);
}

BOOST_AUTO_TEST_CASE(PastTheCommandsOfOneFrame_TheRestAreDropped_WithOneWarning_AndTheNumbersGoOn)
{
	log_capture logs;
	entt::registry& w = world();
	constexpr std::size_t k_asked = aud::command_queue::k_max_starts + 50;
	aud::voice_id last;
	for (std::size_t i = 0; i < k_asked; ++i) last = aud::play(w, named("step"));
	BOOST_TEST(last.value == k_asked);
	BOOST_TEST(logs.count("more than 256 sound commands in one frame") == 1u);
	frames(1);
	BOOST_TEST(audio->stats().waiting == aud::command_queue::k_max_starts);
	BOOST_TEST(aud::play(w, named("step")).value == k_asked + 1);

	for (std::size_t i = 0; i < aud::command_queue::k_max_stops + 50; ++i) BOOST_TEST(aud::stop(w, last));
	BOOST_TEST(logs.count("more than 1024 sound commands in one frame") == 1u);
	std::vector<aud::sound_command> taken;
	play_set().sounds().take(taken);
	BOOST_TEST(taken.size() == aud::command_queue::k_max_stops + 1);
}

BOOST_AUTO_TEST_CASE(AWrongCall_IsToldOnce)
{
	log_capture logs;
	entt::registry& w = world();
	for (int i = 0; i < 5; ++i) {
		BOOST_TEST(!aud::play(w, res::tag{}));
		BOOST_TEST(!aud::play(w, named("step"), { .pitch = std::numeric_limits<float>::infinity() }));
	}
	BOOST_TEST(logs.count("without a name") == 1u);
	BOOST_TEST(logs.count("is no number") == 1u);
}

BOOST_AUTO_TEST_CASE(ParametersFarOutOfRange_AreBroughtIntoIt)
{
	entt::registry& w = world();
	aud::play(w, named("hum"), { .volume = -3.f, .pitch = -5.f, .fade_in_seconds = -1.f });
	BOOST_TEST(settle() < k_quiet);
	BOOST_TEST(voices() == 1u);
	const aud::voice_id loud = aud::play(w, named("hum"), { .volume = 2.f, .pitch = 1e9f });
	BOOST_TEST(near(settle(), 0.5f));
	aud::stop(w, loud, -1.f);
	BOOST_TEST(frames(2) < k_quiet);
	aud::play(w, named("hum"), { .fade_in_seconds = 1e30f });
	BOOST_TEST(settle() < 0.01f);
}

BOOST_AUTO_TEST_CASE(ALongFadeOut_DoesNotOutliveAPauseOrItsSet)
{
	entt::registry& w = world();
	const aud::voice_id first = aud::play(w, named("hum"));
	settle();
	aud::stop(w, first, 1e30f);
	BOOST_TEST(near(frames(2), 0.25f));
	play_set().set_mode(ecs::run_mode::pause);
	frames(1);
	BOOST_TEST(frames(1) == 0.f);

	play_set().set_mode(ecs::run_mode::play);
	const aud::voice_id second = aud::play(w, named("hum"));
	settle();
	aud::stop(w, second, 100.f);
	BOOST_TEST(near(frames(2), 0.25f));
	mgr->destroy_set("play");
	frames(1);
	BOOST_TEST(frames(1) == 0.f);
}

BOOST_AUTO_TEST_CASE(OneMoreOfAFullSound_EndsOneVoice_NotTwo)
{
	entt::registry& w = world();
	sound("fire", "fire", 0.001f, 1.f, R"("loop":true,"max_instances":64)");
	sound("long", "long", 0.001f, 1.f, R"("max_instances":64)");
	sound("solo", "solo", 0.001f, 1.f, R"("max_instances":1)");
	for (int i = 0; i < 48; ++i) aud::play(w, named("fire"));
	for (int i = 0; i < 15; ++i) aud::play(w, named("long"));
	aud::play(w, named("solo"));
	settle();
	BOOST_TEST_REQUIRE(voices() == 64u);
	aud::play(w, named("solo"));
	frames(1);
	BOOST_TEST(voices() == 64u);
}

BOOST_AUTO_TEST_CASE(AShortSourceWithoutAVoice_DoesNotPlayLater)
{
	entt::registry& w = world();
	sound("pair", "pair", 0.1f, 0.1f, R"("max_instances":2)");
	for (int i = 0; i < 6; ++i) source(w, named("pair"));
	BOOST_TEST(near(settle(), 0.2f));
	for (int i = 0; i < 40; ++i) {
		frames(1);
		BOOST_TEST(voices() <= (i < 8 ? 2u : 0u));
	}
}

BOOST_AUTO_TEST_CASE(ASoundAskedForWhileTheWorldsGo_IsNotHeardInTheNextLevel)
{
	const res::tag next = put("next.desc", R"({"__type":"level_desc","name":"next","worlds":[{"__type":"world_desc","name":"n","systems":[]}]})");
	entt::registry& w = world();
	w.on_destroy<aud::audio_source>().connect<+[](entt::registry& reg, entt::entity) { aud::play(reg, named("hum")); }>();
	source(w, named("step"));
	settle();
	BOOST_REQUIRE(scn::request_level(w, next));
	settle();
	BOOST_REQUIRE(play_set().has("n"));
	BOOST_TEST(frames(5) == 0.f);
	BOOST_TEST(voices() == 0u);
}

BOOST_AUTO_TEST_CASE(ARestoredSet_GoesOnWithTheNumbers_StartsItsLoops_AndLeavesShortSourcesSilent)
{
	entt::registry& before = world();
	aud::voice_id old = aud::play(before, named("hum"));
	settle();
	const std::uint64_t last = play_set().sounds().last_voice();
	mgr->destroy_set("play");

	entt::registry& after = world();
	const entt::entity once = source(after, named("step"));
	source(after, named("hum"));
	play_set().restore_run_state(10, 0, last);
	BOOST_TEST(near(settle(), 0.25f));
	BOOST_TEST(voices() == 1u);
	const aud::voice_id fresh = aud::play(after, named("step"));
	BOOST_TEST((fresh != old));
	aud::stop(after, old);
	BOOST_TEST(near(frames(3), 0.75f));

	// What comes after the restore plays as ever.
	frames(10);
	after.get<aud::audio_source>(once).playing = false;
	frames(1);
	after.get<aud::audio_source>(once).playing = true;
	BOOST_TEST(near(frames(1), 0.75f));
}

BOOST_AUTO_TEST_CASE(ASourceFollowsTheTimeOfItsWorld)
{
	entt::registry& w = world();
	entt::registry& menu = world("menu");
	mgr->find("play", "menu")->set_time_mode(scn::world_time_scale::unscaled);
	sound("wind", "wind", 0.125f, 1.f, R"("loop":true)");
	source(w, named("hum"));
	source(menu, named("wind"));
	BOOST_TEST(near(settle(), 0.375f));
	play_set().set_time_scale(0.f);
	BOOST_TEST(near(frames(2), 0.125f));
	play_set().set_mode(ecs::run_mode::pause);
	frames(1);
	BOOST_TEST(frames(1) == 0.f);
	play_set().set_mode(ecs::run_mode::play);
	play_set().set_time_scale(1.f);
	BOOST_TEST(near(frames(2), 0.375f));
}

BOOST_AUTO_TEST_CASE(TwoSoundsOfOneFile_ShareWhatIsDecoded)
{
	entt::registry& w = world();
	sound("low", "both", 0.5f, 0.5f, R"("volume":0.5)");
	sound("high", "both", 0.5f, 0.5f);
	aud::play(w, named("low"));
	aud::play(w, named("high"));
	BOOST_TEST(near(settle(), 0.75f));
	BOOST_TEST(audio->stats().pcm_bytes == 48'000u);
	BOOST_TEST(audio->stats().clip_bytes == file_bytes(0.5f));
}

BOOST_AUTO_TEST_CASE(AChangedFile_IsHeardFromTheNextStart_TheOldVoiceGoesOn)
{
	entt::registry& w = world();
	const aud::voice_id old = aud::play(w, named("hum"));
	BOOST_TEST(near(settle(), 0.25f));
	const res::tag file = tag_of("hum.wav");
	rs->store(file, wav_of(0.125f, 1.f));
	rs->signal_changed(file);
	BOOST_TEST(near(frames(4), 0.25f));
	aud::play(w, named("hum"));
	BOOST_TEST(near(settle(), 0.375f));
	aud::stop(w, old);
	BOOST_TEST(near(frames(2), 0.125f));
}

BOOST_AUTO_TEST_CASE(TheSystemGoes_WhileAFileIsBeingDecoded)
{
	entt::registry& w = world();
	aud::play(w, named("hum"));
	frames(2);
	BOOST_TEST_REQUIRE(audio->stats().waiting == 1u);
	BOOST_TEST_REQUIRE(tasks.load(ds::lane::compute).queued == 1u);
	audio.reset();
	pump();
	BOOST_TEST(tasks.load(ds::lane::compute).queued == 0u);
}

BOOST_AUTO_TEST_CASE(TheFrameStage_PlaysWithTheSystem_AndDropsTheCommandsWithoutIt)
{
	log_capture logs;
	ds::app_data_storage storage;
	storage.construct<scn::context_manager>(*rs, *assembler, systems, hot);
	auto& contexts = storage.require<scn::context_manager>();
	app::frame_stage_registry stages;
	gs::register_audio_frame_stage(stages);
	const auto names = stages.stage_names();
	const auto update = std::ranges::find(names, "update");
	BOOST_TEST_REQUIRE((update != names.end() && std::next(update) != names.end()));
	BOOST_TEST(*std::next(update) == "audio");

	contexts.create_set("play");
	entt::registry& w = contexts.create_context("play", "w", scn::context_kind::runtime).state();
	app::stage_context context{ storage, std::chrono::duration<float>(k_frame) };
	for (std::size_t i = 0; i < 2 * aud::command_queue::k_max_starts; ++i) {
		aud::play(w, named("hum"));
		stages.run(context);
	}
	BOOST_TEST(logs.count("sound commands in one frame") == 0u);

	storage.construct<aud::audio_system>(*rs, tasks);
	aud::play(w, named("hum"));
	for (int i = 0; i < 4; ++i) {
		pump();
		stages.run(context);
	}
	BOOST_TEST(storage.require<aud::audio_system>().stats().voices == 1u);
	storage.destruct<aud::audio_system>();
	storage.destruct<scn::context_manager>();
}

BOOST_AUTO_TEST_CASE(TheFrameStage_TakesTheClipBudgetFromTheSettings)
{
	struct budget_guard
	{
		~budget_guard() { cfg::set_variable("audio/clip_budget_mb", "64"); }
	} guard;
	log_capture logs;
	ds::app_data_storage storage;
	auto& contexts = storage.construct<scn::context_manager>(*rs, *assembler, systems, hot);
	auto& system = storage.construct<aud::audio_system>(*rs, tasks);
	system.set_output(std::make_unique<ear>(heard));
	app::frame_stage_registry stages;
	gs::register_audio_frame_stage(stages);
	app::stage_context context{ storage, std::chrono::duration<float>(k_frame) };
	const auto run = [&](int count) {
		for (int i = 0; i < count; ++i) {
			pump();
			stages.run(context);
		}
	};
	contexts.create_set("play");
	entt::registry& w = contexts.create_context("play", "w", scn::context_kind::runtime).state();
	aud::preload(w, sound("long", "long", 0.1f, 12.f));
	run(4);
	BOOST_TEST(system.stats().clip_bytes == file_bytes(12.f));
	cfg::set_variable("audio/clip_budget_mb", "1");
	run(1);
	BOOST_TEST(system.stats().clip_bytes == 0u);
	BOOST_TEST(logs.count("the 1024 KB of audio/clip_budget_mb") == 1u);

	storage.destruct<aud::audio_system>();
	storage.destruct<scn::context_manager>();
}

BOOST_AUTO_TEST_CASE(AMissingSound_SaysSoOnce_AndPlaysOnceItsFileIsThere)
{
	log_capture logs;
	entt::registry& w = world();
	const res::tag late = put("late.sound.desc", R"({"__type":"sound_desc","__version":1,"clips":["memory://t/late.wav"],"loop":true})");
	source(w, late);
	source(w, late);
	for (int i = 0; i < 10; ++i) {
		aud::play(w, late);
		frames(1);
	}
	BOOST_TEST(logs.count("the sound 'memory://t/late.sound.desc' does not play") == 1u);
	BOOST_TEST(audio->stats().waiting == 0u);

	const res::tag file = tag_of("late.wav");
	rs->store(file, wav_of(0.125f, 1.f));
	rs->signal_changed(file);
	BOOST_TEST(near(frames(6), 0.25f));
}

BOOST_AUTO_TEST_CASE(ADamagedFile_Plays_WithOneLineInTheLog)
{
	log_capture logs;
	entt::registry& w = world();
	rs->store(tag_of("torn.ogg"), torn_ogg());
	const res::tag torn = put("torn.sound.desc", R"({"__type":"sound_desc","__version":1,"clips":["memory://t/torn.ogg"],"max_instances":8})");
	auto cut = wav_of(0.1f, 1.f);
	cut.resize(cut.size() / 2);
	rs->store(tag_of("cut.wav"), cut);
	const res::tag cut_off = put("cut.sound.desc", R"({"__type":"sound_desc","__version":1,"clips":["memory://t/cut.wav"]})");
	for (int i = 0; i < 5; ++i) {
		aud::play(w, torn);
		aud::play(w, cut_off);
	}
	settle();
	BOOST_TEST(voices() == 10u);
	BOOST_TEST(logs.count("torn.ogg' is damaged") == 1u);
	BOOST_TEST(logs.count("cut.wav' is damaged") == 1u);
}

BOOST_AUTO_TEST_CASE(AShortSoundThatIsLate_IsDropped_ALoopIsNot)
{
	entt::registry& w = world();
	aud::play(w, named("step"));
	aud::play(w, named("hum"));
	// Nothing is loaded meanwhile: no pump().
	for (int i = 0; i < 20; ++i) {
		mgr->update(std::chrono::duration<float>(k_frame));
		frame.run(*mgr, audio.get(), k_frame);
	}
	BOOST_TEST(audio->stats().waiting == 2u);
	BOOST_TEST(near(settle(), 0.25f));
	BOOST_TEST(voices() == 1u);
}

BOOST_AUTO_TEST_CASE(WithoutADevice_SoundsEndWithTheTimeOfTheFrames_OfWhichOneCountsAtMostATenthOfASecond)
{
	audio->set_output(nullptr);
	entt::registry& w = world();
	sound("second", "second", 0.5f, 0.3f);
	aud::preload(w, named("second"));
	settle();
	aud::play(w, named("second"));
	frames(1, 10.f);
	frames(1, 10.f);
	BOOST_TEST(voices() == 1u);
	frames(2, 10.f);
	BOOST_TEST(voices() == 0u);
}

BOOST_AUTO_TEST_CASE(TheMusic_IsOne_HoweverOftenItIsAskedFor)
{
	entt::registry& w = world();
	sound("theme", "theme", 0.3f, 3.f, R"("loop":true)");
	for (int i = 0; i < 20; ++i) {
		BOOST_TEST(aud::play_music(w, named("theme"), 0.f));
		frames(1);
	}
	BOOST_TEST(near(heard, 0.3f));
	BOOST_TEST(audio->stats().music == 1u);
	BOOST_TEST(audio->stats().music_fading == 0u);
	BOOST_TEST(voices() == 0u);
	BOOST_TEST(aud::stop_music(w, 0.1f));
	BOOST_TEST(frames(8) == 0.f);
	BOOST_TEST(audio->stats().music == 0u);
	aud::play_music(w, named("theme"), 0.f);
	BOOST_TEST(near(settle(), 0.3f));
}

BOOST_AUTO_TEST_CASE(NewMusic_FadesInAsTheOldFadesOut_WithoutAHole)
{
	entt::registry& w = world();
	sound("day", "day", 0.2f, 5.f, R"("loop":true)");
	sound("night", "night", 0.3f, 5.f, R"("loop":true,"load":"stream")");
	aud::play_music(w, named("day"), 0.f);
	settle();
	aud::play_music(w, named("night"), 0.2f);
	float least = 1.f;
	float most = 0.f;
	for (int i = 0; i < 20; ++i) {
		const float now = frames(1);
		least = std::min(least, now);
		most = std::max(most, now);
	}
	BOOST_TEST(least > 0.19f);
	BOOST_TEST(most < 0.31f);
	BOOST_TEST(near(heard, 0.3f));
	BOOST_TEST(audio->stats().music_fading == 0u);
}

BOOST_AUTO_TEST_CASE(MusicChangedAgainAndAgain_LeavesTwoAtMostToFadeOut)
{
	entt::registry& w = world();
	for (int i = 0; i < 6; ++i) sound(std::format("m{}", i), std::format("m{}", i), 0.05f * static_cast<float>(i + 1), 5.f, R"("loop":true)");
	for (int i = 0; i < 6; ++i) {
		aud::play_music(w, named(std::format("m{}", i)), 2.f);
		frames(5);
		BOOST_TEST(audio->stats().music == 1u);
		BOOST_TEST(audio->stats().music_fading <= 2u);
	}
	BOOST_TEST(near(frames(110), 0.3f));
	BOOST_TEST(audio->stats().music_fading == 0u);
	// Asked for and taken back before it started.
	aud::play_music(w, named("m0"));
	aud::play_music(w, named("m5"));
	BOOST_TEST(near(frames(80), 0.3f));
}

BOOST_AUTO_TEST_CASE(MusicThatCannotBeLoaded_LeavesTheOldOne)
{
	log_capture logs;
	entt::registry& w = world();
	sound("theme", "theme", 0.3f, 3.f, R"("loop":true)");
	aud::play_music(w, named("theme"), 0.f);
	settle();
	const res::tag missing = put("missing.sound.desc", R"({"__type":"sound_desc","__version":1,"clips":["memory://t/missing.wav"]})");
	for (int i = 0; i < 5; ++i) {
		aud::play_music(w, missing, 0.f);
		BOOST_TEST(near(frames(2), 0.3f));
	}
	BOOST_TEST(logs.count("missing.sound.desc' does not play") == 1u);
}

BOOST_AUTO_TEST_CASE(StopAndThenOtherMusic_InOneFrame_LeavesNoHole_TheSameMusicStartsAgain)
{
	entt::registry& w = world();
	aud::play_music(w, climb("theme", "stream"), 0.f);
	frames(20);
	BOOST_TEST(stair() >= 3);
	aud::stop_music(w, 0.f);
	aud::play_music(w, named("theme"), 0.f);
	frames(6);
	BOOST_TEST(stair() <= 2);
	BOOST_TEST(stair() >= 1);

	sound("other", "other", 0.3f, 5.f, R"("loop":true,"load":"stream")");
	frames(40);
	float least = heard;
	aud::stop_music(w, 0.f);
	aud::play_music(w, named("other"), 0.f);
	for (int i = 0; i < 8; ++i) least = std::min(least, frames(1));
	BOOST_TEST(least > 0.15f);
	BOOST_TEST(near(heard, 0.3f));

	// While the new one loads: neither is heard.
	aud::play_music(w, named("theme"), 0.f);
	aud::stop_music(w, 0.f);
	BOOST_TEST(frames(5) == 0.f);
	BOOST_TEST(audio->stats().music == 0u);
}

BOOST_AUTO_TEST_CASE(MusicThereAndBack_IsHeardAsTheLastOneAskedFor)
{
	entt::registry& w = world();
	sound("a", "a", 0.2f, 5.f, R"("loop":true)");
	sound("b", "b", 0.1f, 5.f, R"("loop":true)");
	aud::play_music(w, named("a"), 0.f);
	settle();
	aud::play_music(w, named("b"), 0.4f);
	frames(10);
	aud::play_music(w, named("a"), 0.4f);
	for (int i = 0; i < 30; ++i) {
		const float now = frames(1);
		BOOST_TEST(now > 0.09f);
		BOOST_TEST(now < 0.31f);
	}
	BOOST_TEST(near(heard, 0.2f));
	BOOST_TEST(audio->stats().music_fading == 0u);
}

BOOST_AUTO_TEST_CASE(MusicCommandsInAPause_WaitForItsEnd)
{
	entt::registry& w = world();
	sound("theme", "theme", 0.3f, 5.f, R"("loop":true)");
	play_set().set_mode(ecs::run_mode::pause);
	aud::play_music(w, named("theme"), 0.f);
	BOOST_TEST(frames(10) == 0.f);
	BOOST_TEST(audio->stats().music == 0u);
	play_set().set_mode(ecs::run_mode::play);
	BOOST_TEST(near(settle(), 0.3f));
	play_set().set_mode(ecs::run_mode::pause);
	aud::stop_music(w, 0.f);
	frames(5);
	BOOST_TEST(audio->stats().music == 1u);
	play_set().set_mode(ecs::run_mode::play);
	BOOST_TEST(frames(2) == 0.f);
	BOOST_TEST(audio->stats().music == 0u);
}

BOOST_AUTO_TEST_CASE(AStrangeFadeOfTheMusic_IsBroughtIntoRange)
{
	entt::registry& w = world();
	sound("theme", "theme", 0.3f, 5.f, R"("loop":true)");
	for (const float fade : { -1.f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity() }) {
		aud::play_music(w, named("theme"), fade);
		BOOST_TEST(near(settle(), 0.3f));
		aud::stop_music(w, fade);
		BOOST_TEST(frames(3) == 0.f);
	}
	aud::play_music(w, named("theme"), 0.f);
	settle();
	aud::stop_music(w, 1e9f);
	// 60 seconds and a little more, in frames of the most that counts.
	frames(300, 0.1f);
	BOOST_TEST(near(heard, 0.15f));
	frames(310, 0.1f);
	BOOST_TEST(audio->stats().music_fading == 0u);
}

BOOST_AUTO_TEST_CASE(WhileTheWorldsGo_AQueueTakesNothing_AndKeepsTheMusicAskedForBefore)
{
	aud::command_queue queue("s");
	const aud::play_params params;
	queue.play(1, named("hum"), params);
	queue.play_music(1, named("hum"), 1.f);
	queue.preload(1, named("hum"));
	queue.worlds_go();
	const aud::voice_id late = queue.play(1, named("hum"), params);
	BOOST_TEST(late.value == 2u);
	queue.play_music(1, named("step"), 1.f);
	queue.stop_music(1, 1.f);
	queue.worlds_gone();
	queue.play(2, named("step"), params);
	std::vector<aud::sound_command> taken;
	queue.take(taken);
	BOOST_TEST_REQUIRE(taken.size() == 2u);
	BOOST_TEST((taken[0].what == aud::sound_command::kind::play_music));
	BOOST_TEST(taken[0].sound.view() == named("hum").view());
	BOOST_TEST((taken[1].voice == aud::voice_id{ 3 }));
}

BOOST_AUTO_TEST_CASE(TheMusic_StandsInPause_NotWhenTheTimeStands_AndGoesOnFromItsPlace)
{
	for (const char* load : { "memory", "stream" }) {
		entt::registry& w = world();
		aud::play_music(w, climb(std::format("theme_{}", load), load), 0.f);
		frames(10);
		const long before = stair();
		BOOST_TEST(before >= 1);
		play_set().set_mode(ecs::run_mode::pause);
		BOOST_TEST(frames(50) == 0.f);
		BOOST_TEST(audio->stats().music == 1u);
		play_set().set_mode(ecs::run_mode::play);
		frames(10);
		BOOST_TEST(stair() == before + 2);
		play_set().set_time_scale(0.f);
		frames(10);
		BOOST_TEST(stair() == before + 4);
		play_set().set_time_scale(1.f);
		mgr->destroy_set("play");
		frames(2);
	}
}

BOOST_AUTO_TEST_CASE(TheMusic_GoesOnInTheNextLevel)
{
	const res::tag next = put("next.desc", R"({"__type":"level_desc","name":"next","worlds":[{"__type":"world_desc","name":"n","systems":[]}]})");
	entt::registry& w = world();
	aud::play_music(w, climb("theme", "stream"), 0.f);
	aud::play(w, named("hum"));
	frames(10);
	BOOST_REQUIRE(scn::request_level(w, next));
	frames(5);
	BOOST_REQUIRE(play_set().has("n"));
	BOOST_TEST(voices() == 0u);
	const long there = stair();
	frames(10);
	BOOST_TEST(stair() == there + 2);
	BOOST_TEST(there >= 2);
}

// #2195: a game that waits for the picture of its next level.
BOOST_AUTO_TEST_CASE(WhileTheNextLevelWaitsForItsPicture_TheMusicGoesOnAndChanges_TheSoundsStand)
{
	sound("day", "day", 0.2f, 5.f, R"("loop":true)");
	sound("night", "night", 0.3f, 5.f, R"("loop":true)");
	const res::tag next = put("next.desc", R"({"__type":"level_desc","name":"next","worlds":[{"__type":"world_desc","name":"n","systems":[]}]})");
	gs::first_picture first(*mgr, *rs, tasks);
	picture = &first;
	rnd::frame_context drawn;
	drawn.backbuffer_size = { 64, 64 };
	const auto show = [&] {
		for (int i = 0; i < 2; ++i) first.frame_drawn(drawn);
		BOOST_REQUIRE((first.shows() == gs::first_picture::screen::picture));
	};

	// Of the first level nothing is heard before its picture.
	entt::registry& w = world();
	first.wait_for(play_set(), std::chrono::seconds{ 5 });
	aud::play_music(w, named("day"), 0.f);
	BOOST_TEST(frames(5) == 0.f);
	show();
	BOOST_TEST(near(settle(), 0.2f));

	mgr->set_on_level_switched([&first](scn::context_set& set) { first.wait_for(set, std::chrono::seconds{ 5 }); });
	BOOST_REQUIRE(scn::request_level(w, next));
	float least = 1.f;
	float most = 0.f;
	const auto listen = [&](int count) {
		for (int i = 0; i < count; ++i) {
			least = std::min(least, frames(1));
			most = std::max(most, heard);
		}
	};
	listen(5);
	BOOST_REQUIRE(play_set().has("n"));
	entt::registry& n = mgr->find("play", "n")->state();
	aud::play_music(n, named("night"), 0.2f);
	aud::play(n, named("hum"));
	listen(20);
	BOOST_TEST((play_set().mode() == ecs::run_mode::pause));
	BOOST_TEST(least > 0.19f);
	BOOST_TEST(most < 0.31f);
	BOOST_TEST(near(heard, 0.3f));
	show();
	BOOST_TEST(near(settle(), 0.55f));
	mgr->set_on_level_switched(nullptr);
	picture = nullptr;
}

BOOST_AUTO_TEST_CASE(MusicAskedForBesideTheNextLevel_Plays_ThatOfWorldsBeingDestroyedDoesNot)
{
	sound("boss", "boss", 0.3f, 3.f, R"("loop":true)");
	entt::registry& w = world();
	w.on_destroy<aud::audio_source>().connect<+[](entt::registry& reg, entt::entity) {
		aud::play_music(reg, named("hum"), 0.f);
		aud::play(reg, named("hum"));
	}>();
	source(w, named("step"));
	aud::play_music(w, named("boss"), 0.f);
	aud::play(w, named("hum"));
	play_set().clear();
	BOOST_TEST(near(settle(), 0.3f));
	BOOST_TEST(voices() == 0u);
	BOOST_TEST(audio->stats().music == 1u);
}

BOOST_AUTO_TEST_CASE(PlayAndStop_TwentyTimes_LeavesNoMusicBehind)
{
	sound("theme", "theme", 0.3f, 3.f, R"("loop":true,"load":"stream")");
	for (int i = 0; i < 20; ++i) {
		aud::play_music(world(), named("theme"), 0.f);
		frames(i % 6);
		BOOST_TEST(heard < 0.31f);
		BOOST_TEST(audio->stats().music <= 1u);
		mgr->destroy_set("play");
		if (i % 3 != 0) continue;
		BOOST_TEST(frames(2) == 0.f);
		BOOST_TEST(audio->stats().music == 0u);
	}
	BOOST_TEST(frames(3) == 0.f);
	BOOST_TEST(audio->stats().music == 0u);

	// And the switch to Edit.
	aud::play_music(world(), named("theme"), 0.f);
	BOOST_TEST(near(settle(), 0.3f));
	play_set().set_mode(ecs::run_mode::edit);
	BOOST_TEST(frames(2) == 0.f);
	BOOST_TEST(audio->stats().music == 0u);
}

BOOST_AUTO_TEST_CASE(TheMusicOfASetThatIsBuiltAgain_WaitsForIt_AndEndsWithTheTicket)
{
	aud::play_music(world(), climb("theme", "stream"), 0.f);
	frames(10);
	const long before = stair();
	std::shared_ptr<void> ticket = play_set().sounds().music_ticket();
	mgr->destroy_set("play");
	BOOST_TEST(frames(20) == 0.f);
	BOOST_TEST(audio->stats().music == 1u);
	world();
	play_set().sounds().keep_music(ticket);
	ticket.reset();
	frames(10);
	BOOST_TEST(stair() == before + 2);
	BOOST_TEST(audio->stats().music == 1u);

	ticket = play_set().sounds().music_ticket();
	mgr->destroy_set("play");
	frames(3);
	BOOST_TEST(audio->stats().music == 1u);
	ticket.reset();
	BOOST_TEST(frames(2) == 0.f);
	BOOST_TEST(audio->stats().music == 0u);
}

BOOST_AUTO_TEST_CASE(TheMusic_TakesNoPlaceOfOtherSounds)
{
	entt::registry& w = world();
	audio->set_max_streams(1);
	sound("theme", "theme", 0.3f, 5.f, R"("loop":true,"load":"stream","category":"sfx")");
	sound("speech", "speech", 0.1f, 5.f, R"("load":"stream")");
	aud::play_music(w, named("theme"), 0.f);
	aud::play(w, named("speech"));
	BOOST_TEST(near(settle(), 0.4f));
	aud::play(w, named("speech"));
	BOOST_TEST(near(settle(), 0.4f));
	BOOST_TEST(audio->stats().streams == 1u);
	BOOST_TEST(audio->stats().music == 1u);
}

// EPIC-75 section 9: a recorded run replays the same without any sound.
BOOST_AUTO_TEST_CASE(AGameWithSoundAndOneWithout_EndInTheSameState)
{
	const auto play = [](audio_env& env, bool with_audio) {
		env.sound("varied", "varied", 0.1f, 0.2f, R"("volume_jitter":0.5,"pitch_jitter":0.2,"max_instances":2)");
		env.systems.register_system<&gamble>("test::gamble", { .phase = ecs::phase::update });
		env.mgr->catalog().add<gambler>("test.gambler", desc::bind_described<gambler>("test.gambler", 1, desc::schema_kind::component));
		scn::context_set& set = env.play_set();
		env.mgr->create_context("play", "w", scn::context_kind::runtime, { "test::gamble" });
		set.set_seed(7);
		if (!with_audio) env.audio.reset();
		env.frames(200);
		if (with_audio) BOOST_TEST(env.audio->stats().pcm_bytes > 0u);
		return gs::digest_of(*env.mgr, set);
	};
	audio_env silent;
	const gs::state_digest heard_run = play(*this, true);
	const gs::state_digest silent_run = play(silent, false);
	BOOST_TEST(!gs::first_difference(heard_run, silent_run).has_value());
	const auto& me = world().get<gambler>(world().view<gambler>().front());
	BOOST_TEST(me.voice > 1u);
}

// A recording of a game heard through a device is replayed without one: AC 4 of #1974.
BOOST_AUTO_TEST_CASE(ADeviceThatPlaysIsLostAndMuted_ChangesNothingInTheGame)
{
	const auto play = [](audio_env& env, const std::shared_ptr<test_util::sound_card>& card) {
		env.sound("varied", "varied", 0.1f, 0.2f, R"("volume_jitter":0.5,"pitch_jitter":0.2,"max_instances":2)");
		env.systems.register_system<&gamble>("test::gamble", { .phase = ecs::phase::update });
		env.mgr->catalog().add<gambler>("test.gambler", desc::bind_described<gambler>("test.gambler", 1, desc::schema_kind::component));
		scn::context_set& set = env.play_set();
		env.mgr->create_context("play", "w", scn::context_kind::runtime, { "test::gamble" });
		set.set_seed(7);
		aud::device_times times;
		times.fade_out = std::chrono::milliseconds(5);
		times.close = std::chrono::seconds(30);
		if (card) env.audio->set_output(std::make_unique<aud::device_output>(std::make_unique<test_util::card_device>(card), times));
		for (int i = 0; i < 200; ++i) {
			env.frames();
			if (!card) continue;
			if (i == 50) {
				const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(30);
				while (!card->plays() && std::chrono::steady_clock::now() < limit) std::this_thread::sleep_for(std::chrono::milliseconds(1));
				BOOST_TEST(card->plays());
			}
			card->play(960);
			if (i == 100) env.audio->set_muted(true);
			if (i == 120) env.audio->set_volumes({ .master = 0.5f });
			if (i == 150) card->set(&test_util::sound_card::running, false);
		}
		return gs::digest_of(*env.mgr, set);
	};
	audio_env without;
	const gs::state_digest heard_run = play(*this, std::make_shared<test_util::sound_card>());
	const gs::state_digest silent_run = play(without, nullptr);
	BOOST_TEST(!gs::first_difference(heard_run, silent_run).has_value());
	audio.reset();
}

BOOST_AUTO_TEST_CASE(AnotherOutputTakesTheSounds_WhereTheyAre)
{
	const auto card = std::make_shared<test_util::sound_card>();
	aud::device_times times;
	times.fade_out = std::chrono::milliseconds(5);
	times.close = std::chrono::seconds(30);
	entt::registry& w = world();
	aud::play_music(w, climb("theme", "memory"), 0.f);
	frames(10);
	const long first = stair();
	BOOST_TEST(first >= 1);

	audio->set_output(std::make_unique<aud::device_output>(std::make_unique<test_util::card_device>(card), times));
	const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(30);
	while (!card->plays() && std::chrono::steady_clock::now() < limit) {
		frames(1, 0.f);
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	BOOST_TEST_REQUIRE(card->plays());
	frames(1, 0.f);
	const std::vector<float> on_card = card->play(4800);
	BOOST_TEST(std::lround(on_card.back() / k_stair) == first + 1);

	audio->set_output(std::make_unique<ear>(heard));
	BOOST_TEST(card->get(&test_util::sound_card::let_go));
	frames(5);
	BOOST_TEST(stair() == first + 2);
	BOOST_TEST(audio->stats().music == 1u);
}

BOOST_AUTO_TEST_CASE(ASoundIsExpected_WhileAWorldWithSoundsRuns_AndThePersonIsThere)
{
	struct listener final : aud::sound_output
	{
		explicit listener(bool& where) : expected(where) {}
		void advance(aud::mixer&, float) override {}
		void expect_sound(bool is_expected) override { expected = is_expected; }
		bool& expected;
	};
	bool expected = false;
	audio->set_output(std::make_unique<listener>(expected));
	const auto expects = [&] {
		frames(1);
		return expected;
	};
	entt::registry& w = world();
	BOOST_TEST(!expects());
	aud::stop_music(w);
	BOOST_TEST(!expects());
	aud::preload(w, named("step"));
	BOOST_TEST(expects());
	BOOST_TEST(expects());
	audio->set_focused(false);
	BOOST_TEST(!expects());
	audio->set_focused(true);
	BOOST_TEST(expects());
	// The menu of a game whose time stands: its ui sounds.
	play_set().set_time_scale(0.f);
	BOOST_TEST(expects());
	play_set().set_time_scale(1.f);
	play_set().set_mode(ecs::run_mode::pause);
	BOOST_TEST(!expects());
	play_set().set_mode(ecs::run_mode::play);
	BOOST_TEST(expects());
	play_set().set_mode(ecs::run_mode::edit);
	BOOST_TEST(!expects());

	entt::registry& other = world("w", "other");
	const entt::entity lamp = source(other, named("hum"));
	other.get<aud::audio_source>(lamp).playing = false;
	BOOST_TEST(expects());
}

BOOST_AUTO_TEST_CASE(MutedSounds_GoOnUnheard)
{
	entt::registry& w = world();
	aud::play(w, named("hum"));
	aud::play_music(w, climb("theme", "stream"), 0.f);
	BOOST_TEST(frames(8) > 0.26f);
	audio->set_muted(true);
	BOOST_TEST(frames(3) < k_quiet);
	BOOST_TEST(voices() == 1u);
	audio->set_muted(false);
	BOOST_TEST(frames(3) > 0.25f + 1.5f * k_stair);
}

BOOST_AUTO_TEST_CASE(AGameWithoutFocus_IsMuted_UnlessThePlayerSwitchedThatOff)
{
	ds::app_data_storage storage;
	app::frame_stage_registry stages;
	gs::register_mute_in_background_stage(stages);
	const auto names = stages.stage_names();
	BOOST_TEST_REQUIRE((std::ranges::find(names, "mute_in_background") < std::ranges::find(names, "update")));
	app::stage_context context{ storage, std::chrono::duration<float>(k_frame) };
	stages.run(context);

	auto& input = storage.construct<inp::input_system>();
	auto& system = storage.construct<aud::audio_system>(*rs, tasks);
	system.set_output(std::make_unique<ear>(heard));
	audio.reset();
	entt::registry& w = world();
	aud::play(w, named("hum"));
	const auto hear = [&](int count) {
		for (int i = 0; i < count; ++i) {
			stages.run(context);
			pump();
			frame.run(*mgr, &system, k_frame);
		}
		return heard;
	};
	int window = 0;
	input.on_window_created(&window);
	BOOST_TEST(near(hear(4), 0.25f));
	input.on_window_focus_lost(&window);
	BOOST_TEST(hear(3) < k_quiet);
	input.on_window_focus_gained(&window);
	BOOST_TEST(near(hear(3), 0.25f));

	cfg::reset_layers_for_tests();
	{
		gs::game_settings_registry registry;
		gs::game_settings settings;
		registry.add("game", settings);
		gs::audio_settings::declare(settings);
		BOOST_TEST(settings.set(gs::setting_bool{ gs::find_setting(settings, "audio/mute_in_background") }, false));
		storage.construct<gs::audio_settings>().update(registry);
	}
	input.on_window_focus_lost(&window);
	BOOST_TEST(near(hear(3), 0.25f));
	cfg::reset_layers_for_tests();
	storage.destruct<aud::audio_system>();
}

BOOST_AUTO_TEST_CASE(TheVolumesOfThePlayer_AreSquared_AndMultiplied_AndTheMuteComesBackToThem)
{
	entt::registry& w = world();
	// Before anything was mixed: the first sound must not begin at the full volume.
	audio->set_volumes({ .master = 0.5f });
	aud::play(w, named("hum"));
	float loudest = 0.f;
	for (int i = 0; i < 6; ++i) loudest = std::max(loudest, frames(1, 0.004f));
	BOOST_TEST(loudest < 0.0635f);
	BOOST_TEST(near(frames(3), 0.0625f));

	const auto groups = [](float music, float sfx) { return std::array<float, aud::k_category_count>{ music, sfx, 1.f, 1.f }; };
	audio->set_volumes({ .master = 1.f, .groups = groups(1.f, 0.5f) });
	BOOST_TEST(near(frames(3), 0.0625f));
	audio->set_volumes({ .master = 1.f, .groups = groups(0.f, 1.f) });
	BOOST_TEST(near(frames(3), 0.25f));
	audio->set_volumes({ .master = 0.5f });
	audio->set_muted(true);
	BOOST_TEST(frames(3) < k_quiet);
	audio->set_volumes({ .master = 0.8f });
	BOOST_TEST(frames(3) < k_quiet);
	audio->set_muted(false);
	BOOST_TEST(near(frames(3), 0.16f));
}

BOOST_AUTO_TEST_CASE(AVolumeChangedWhileASoundPlays_DoesNotClick)
{
	auto output = std::make_unique<ear>(heard);
	const std::vector<float>& block = output->buffer;
	audio->set_output(std::move(output));
	entt::registry& w = world();
	aud::play(w, named("hum"));
	settle();
	float before = heard;
	float steepest = 0.f;
	for (const float master : { 0.f, 1.f, 0.3f, 0.9f, 0.f }) {
		audio->set_volumes({ .master = master });
		for (int i = 0; i < 2; ++i) {
			frames(1);
			for (std::size_t at = 1; at < block.size(); at += 2) {
				steepest = std::max(steepest, std::abs(block[at] - before));
				before = block[at];
			}
		}
	}
	BOOST_TEST(before < k_quiet);
	BOOST_TEST(steepest < 0.002f);
}

BOOST_AUTO_TEST_CASE(TheFrameStage_TakesTheVolumes_AndSaysOnceThatTheSoundIsOff)
{
	cfg::reset_layers_for_tests();
	std::vector<std::string> said;
	const engine::log_sink_handle sink = engine::add_log_sink([&said](std::string_view, engine::log_level, std::string_view message) {
		if (message.find("the sound is off") != std::string_view::npos) said.emplace_back(message);
	});
	ds::app_data_storage storage;
	storage.construct<scn::context_manager>(*rs, *assembler, systems, hot);
	auto& contexts = storage.require<scn::context_manager>();
	auto& registry = storage.construct<gs::game_settings_registry>();
	storage.construct<gs::audio_settings>();
	storage.construct<aud::audio_system>(*rs, tasks).set_output(std::make_unique<ear>(heard));
	gs::game_settings settings;
	registry.add("game", settings);
	gs::audio_settings::declare(settings);
	const gs::setting_float master{ gs::find_setting(settings, "audio/master") };
	BOOST_TEST(settings.set(master, 0.f));

	app::frame_stage_registry stages;
	gs::register_audio_frame_stage(stages);
	app::stage_context context{ storage, std::chrono::duration<float>(k_frame) };
	const auto hear = [&](int count) {
		for (int i = 0; i < count; ++i) {
			pump();
			stages.run(context);
		}
		return heard;
	};
	contexts.level_set().set_mode(ecs::run_mode::edit); // as the editor's level is
	hear(2);
	BOOST_TEST(said.empty());
	contexts.create_set("play");
	entt::registry& w = contexts.create_context("play", "w", scn::context_kind::runtime).state();
	aud::play(w, named("hum"));
	BOOST_TEST(hear(5) < k_quiet);
	BOOST_TEST_REQUIRE(said.size() == 1u);
	BOOST_TEST(said[0] == "the sound is off: game/audio/master is 0");

	BOOST_TEST(settings.set(master, 0.5f));
	BOOST_TEST(near(hear(3), 0.0625f));
	contexts.find_set("play")->set_mode(ecs::run_mode::edit);
	hear(1);
	contexts.find_set("play")->set_mode(ecs::run_mode::play);
	hear(1);
	BOOST_TEST(said.size() == 1u);

	registry.remove(settings);
	storage.destruct<aud::audio_system>();
	storage.destruct<scn::context_manager>();
	cfg::reset_layers_for_tests();
}

BOOST_AUTO_TEST_CASE(APreview_IsHeardWhateverThePlayerChose_AndTheGameKnowsNothingOfIt)
{
	entt::registry& w = world();
	aud::play(w, named("hum"));
	settle();
	const aud::audio_stats before = audio->stats();
	audio->set_volumes({ .master = 0.f });
	audio->set_muted(true);
	frames(3);
	BOOST_TEST(std::abs(heard) < k_quiet);

	const auto clip = require_loaded<aud::clip_resource>(tag_of("short.wav"));
	audio->play_preview(*clip.get(), {});
	BOOST_TEST((audio->preview().state == aud::preview_state::loading));
	BOOST_TEST(near(frames(2), 0.5f));
	BOOST_TEST((audio->preview().state == aud::preview_state::playing));
	const aud::audio_stats during = audio->stats();
	BOOST_TEST(during.voices == before.voices);
	BOOST_TEST(during.streams == before.streams);
	BOOST_TEST(during.pcm_bytes == before.pcm_bytes);
	BOOST_TEST(during.music == before.music);

	BOOST_TEST(std::abs(frames(10)) < k_quiet);
	BOOST_TEST((audio->preview().state == aud::preview_state::none));
}

BOOST_AUTO_TEST_CASE(APreview_TellsItsPlaceInTheFile_AlsoInTheNextRoundOfALoop)
{
	rs->store(tag_of("climb.wav"), stairs());
	const auto clip = require_loaded<aud::clip_resource>(tag_of("climb.wav"));
	audio->play_preview(*clip.get(), { .loop = true });
	frames(50);
	aud::preview_status now = audio->preview();
	BOOST_TEST(now.length_seconds == 4.0, boost::test_tools::tolerance(1e-6));
	BOOST_TEST(std::abs(now.position_seconds - 1.0) < 0.05);
	BOOST_TEST(std::abs(stair() - 10) <= 1);
	frames(200);
	now = audio->preview();
	BOOST_TEST((now.state == aud::preview_state::playing));
	BOOST_TEST(std::abs(now.position_seconds - 1.0) < 0.05);

	audio->play_preview(*clip.get(), { .pitch = 2.f });
	frames(50);
	BOOST_TEST(std::abs(audio->preview().position_seconds - 2.0) < 0.1);
	audio->change_preview(1.f, 0.5f);
	frames(50);
	BOOST_TEST(std::abs(audio->preview().position_seconds - 2.5) < 0.1);
}

BOOST_AUTO_TEST_CASE(TheEndOfAProgram_TellsWhatWasStarted_AndNothingWhenNothingWas)
{
	std::vector<std::string> said;
	const auto sink = engine::add_log_sink([&said](std::string_view category, engine::log_level, std::string_view message) {
		if (category == "audio") said.emplace_back(message);
	});
	entt::registry& w = world();
	const auto clip = require_loaded<aud::clip_resource>(tag_of("short.wav"));
	audio->play_preview(*clip.get(), {});
	frames(3);
	audio->log_summary();
	BOOST_TEST(said.empty());

	sound("click", "click", 0.1f, 0.1f, R"("category":"ui")");
	aud::play(w, named("step"));
	aud::play(w, named("step"));
	aud::play(w, named("click"));
	aud::play_music(w, named("hum"));
	settle();
	audio->log_summary();
	BOOST_TEST_REQUIRE(said.size() == 1u);
	BOOST_TEST(said.front() == "sounds started: 1 music, 2 sfx, 1 ui, 0 voice; through no device, lost 0 times; 0 interruptions");
}

BOOST_AUTO_TEST_CASE(APreviewOfADamagedFile_IsAmongTheDamagedOnes)
{
	log_capture logs;
	rs->store(tag_of("torn.ogg"), torn_ogg());
	const auto clip = require_loaded<aud::clip_resource>(tag_of("torn.ogg"));
	BOOST_TEST(audio->damaged_files().empty());
	audio->play_preview(*clip.get(), {});
	frames(10);
	BOOST_TEST(audio->damaged_files().size() == 1u);
	BOOST_TEST(audio->damaged_files().contains(tag_of("torn.ogg")));
	BOOST_TEST(logs.count("is damaged") == 1u);
}

BOOST_AUTO_TEST_CASE(ANewPreviewEndsTheOldOne_AndNoVolumeMakesItLouderThanTheFile)
{
	const auto hum = require_loaded<aud::clip_resource>(tag_of("hum.wav"));
	const auto step = require_loaded<aud::clip_resource>(tag_of("short.wav"));
	audio->play_preview(*step.get(), { .loop = true });
	frames(3);
	audio->play_preview(*hum.get(), { .volume = 4.f, .loop = true });
	BOOST_TEST(near(frames(3), 0.25f));
	audio->change_preview(0.5f, 1.f);
	BOOST_TEST(near(frames(3), 0.125f));
	audio->change_preview(std::numeric_limits<float>::quiet_NaN(), 1.f);
	BOOST_TEST(std::abs(frames(3)) < k_quiet);
	audio->stop_preview();
	BOOST_TEST((audio->preview().state == aud::preview_state::none));
}

BOOST_AUTO_TEST_CASE(NoDeviceIsOpened_WithoutAWindow_InFixedTime_AndWhenTheConfigurationSaysSo)
{
	log_capture logs;
	const app::deterministic_time wall{};
	const app::deterministic_time fixed{ .fixed_dt = 0.016f };
	BOOST_TEST(gs::opens_sound_device("auto", true, wall));
	BOOST_TEST(!gs::opens_sound_device("auto", false, wall));
	BOOST_TEST(!gs::opens_sound_device("auto", true, fixed));
	BOOST_TEST(!gs::opens_sound_device("null", true, wall));
	BOOST_TEST(logs.count("audio/backend") == 0u);
	BOOST_TEST(gs::opens_sound_device("alsa", true, wall));
	BOOST_TEST(logs.count("audio/backend is 'auto' or 'null', not 'alsa'") == 1u);
}

#if SNK_TEST_COUNTS_HEAP
BOOST_AUTO_TEST_CASE(AWarmFrameOfAThousandSources_TakesNothingFromTheHeap)
{
	audio->set_output(nullptr);
	entt::registry& w = world();
	for (const char* name : { "fire", "lamp" }) sound(name, name, 0.001f, 0.5f, R"("loop":true,"max_instances":64)");
	for (int i = 0; i < 1000; ++i) source(w, named(i % 2 == 0 ? "fire" : "lamp"));
	sound("long", "long", 0.001f, 10.f, R"("max_instances":64)");
	sound("told", "told", 0.001f, 10.f, R"("load":"stream","max_instances":64)");
	aud::play_music(w, climb("theme", "stream"));
	for (int i = 0; i < 8; ++i) {
		aud::play(w, named("long"));
		aud::play(w, named("told"));
	}
	frames(10);
	BOOST_TEST_REQUIRE(audio->stats().streams == 8u);
	BOOST_TEST_REQUIRE(audio->stats().sources == 1000u);
	BOOST_TEST_REQUIRE(voices() == 64u);

	constexpr int k_frames = 20;
	const auto begun = std::chrono::steady_clock::now();
	test_util::heap_allocation_counter heap;
	for (int i = 0; i < k_frames; ++i) frame.run(*mgr, audio.get(), k_frame);
	heap.stop();
	const std::chrono::duration<double, std::micro> spent = std::chrono::steady_clock::now() - begun;
	BOOST_TEST(heap.count() == 0u, test_util::heap_allocation_report());
	BOOST_TEST_MESSAGE("1000 audio sources, 64 voices: " << spent.count() / k_frames << " us a frame, the mixing included");
}
#endif

BOOST_AUTO_TEST_SUITE_END()
