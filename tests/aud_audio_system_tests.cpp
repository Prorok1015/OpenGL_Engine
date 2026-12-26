#include <boost/test/unit_test.hpp>
#include "heap_allocation_counter.hpp"
#include "test_scene_env.hpp"
#include <snk/audio/aud_audio.h>
#include <snk/audio/aud_audio_source.h>
#include <snk/audio/aud_audio_system.h>
#include <snk/audio/aud_command_queue.h>
#include <snk/audio/aud_sound_resource.h>
#include <snk/common/logger/engine_log_sinks.h>
#include <snk/game/gs_audio_frame_stage.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_scene_switch.h>
#include <snk/scene/level/scn_world_snapshot.h>
#include <snk/scene/scn_component_catalog.h>
#include <algorithm>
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
#include <utility>
#include <vector>

// Sounds of the worlds (EPIC-75 sections 5 to 8, #1972), heard through the buffer the mixer renders into. Each sound holds one
// constant level, so what is heard tells which sounds play.

namespace {

constexpr std::uint32_t k_rate = 48000;
constexpr float k_frame = 0.02f;
constexpr float k_quiet = 0.001f;

bool near(float heard, float expected) { return std::abs(heard - expected) < 0.01f; }

std::vector<std::byte> wav_of(float level, float seconds)
{
	std::vector<std::byte> out;
	const auto put = [&out](std::uint32_t value, int size) {
		for (int i = 0; i < size; ++i) out.push_back(static_cast<std::byte>((value >> (8 * i)) & 0xFFu));
	};
	const auto text = [&out](std::string_view name) {
		for (const char c : name) out.push_back(static_cast<std::byte>(c));
	};
	const auto frames = static_cast<std::uint32_t>(std::lround(seconds * static_cast<float>(k_rate)));
	const std::uint32_t bytes = frames * 2;
	text("RIFF");
	put(36 + bytes, 4);
	text("WAVEfmt ");
	put(16, 4);
	put(1, 2);
	put(1, 2);
	put(k_rate, 4);
	put(k_rate * 2, 4);
	put(2, 2);
	put(16, 2);
	text("data");
	put(bytes, 4);
	const auto sample = static_cast<std::uint32_t>(std::lround(level * 32768.f));
	for (std::uint32_t i = 0; i < frames; ++i) put(sample, 2);
	return out;
}

std::vector<std::byte> fixture_file(std::string_view name)
{
	const auto path = std::filesystem::path(SNK_REPO_ROOT_DIR) / "tests/data/audio" / name;
	std::ifstream file(path, std::ios::binary);
	BOOST_REQUIRE_MESSAGE(file.good(), "no fixture " << path.string());
	std::vector<std::byte> out;
	for (std::istreambuf_iterator<char> it(file), end; it != end; ++it) out.push_back(static_cast<std::byte>(*it));
	return out;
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

// Mixes as null_output does and keeps the last frame.
struct ear final : aud::sound_output
{
	explicit ear(float& level) : heard(level) {}

	void advance(aud::mixer& voices, float seconds) override
	{
		buffer.assign(static_cast<std::size_t>(std::lround(seconds * static_cast<float>(voices.sample_rate()))) * aud::mixer::k_channels, 0.f);
		voices.render(buffer);
		heard = buffer.empty() ? 0.f : buffer.back();
	}

	float& heard;
	std::vector<float> buffer;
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
			frame.run(*mgr, *audio, seconds);
		}
		return heard;
	}
	// Enough for the load, the decoding and the start, less than the 0.1 s of a short sound.
	float settle() { return frames(4); }

	std::size_t voices() const { return audio->stats().voices; }

	std::shared_ptr<scn::hot_reload_manager> hot;
	ecs::system_factory systems;
	std::unique_ptr<scn::context_manager> mgr;
	std::unique_ptr<aud::audio_system> audio;
	gs::audio_frame frame;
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
	BOOST_TEST(logs.count("more than 64 sounds at once") == 1u);
}

BOOST_AUTO_TEST_CASE(MoreLoopedSourcesThanVoices_DoNotTakeTurns)
{
	log_capture logs;
	entt::registry& w = world();
	for (const char* name : { "fire", "lamp" }) sound(name, name, 0.001f, 0.1f, R"("loop":true,"max_instances":64)");
	std::vector<entt::entity> fires;
	for (int i = 0; i < 100; ++i) fires.push_back(source(w, named(i % 2 == 0 ? "fire" : "lamp")));
	settle();
	BOOST_TEST(voices() == 64u);
	BOOST_TEST(near(frames(10), 0.064f));
	BOOST_TEST(logs.count("more than 64 sounds at once") == 1u);
	for (int i = 0; i < 60; ++i) w.destroy(fires[static_cast<std::size_t>(i)]);
	frames(3);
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

BOOST_AUTO_TEST_CASE(PastTheBudget_WhatDoesNotPlayGoesFirst_AndWhatDoesNotFitIsNotPlayed)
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

	for (int i = 0; i < 3; ++i) {
		aud::play(w, named("d"));
		frames(1);
	}
	BOOST_TEST(voices() == 2u);
	BOOST_TEST(audio->stats().waiting == 0u);
	BOOST_TEST(logs.count("audio/pcm_budget_mb") == 1u);
	frames(40);
	aud::play(w, named("d"));
	BOOST_TEST(near(settle(), 0.1f));
}

BOOST_AUTO_TEST_CASE(PastTheCommandsOfOneFrame_TheRestAreDropped_WithOneWarning)
{
	log_capture logs;
	entt::registry& w = world();
	std::size_t taken = 0;
	for (std::size_t i = 0; i < aud::command_queue::k_max_starts + 50; ++i) taken += aud::play(w, named("step")) ? 1u : 0u;
	BOOST_TEST(taken == aud::command_queue::k_max_starts);
	BOOST_TEST(logs.count("sound commands in one frame") == 1u);
	frames(1);
	BOOST_TEST(static_cast<bool>(aud::play(w, named("step"))));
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
	auto file = fixture_file("tone_mono.ogg");
	file[file.size() / 2] ^= std::byte{ 0xFF };
	rs->store(tag_of("torn.ogg"), file);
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
		frame.run(*mgr, *audio, k_frame);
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

#if SNK_TEST_COUNTS_HEAP
BOOST_AUTO_TEST_CASE(AWarmFrameOfAThousandSources_TakesNothingFromTheHeap)
{
	audio->set_output(nullptr);
	entt::registry& w = world();
	for (const char* name : { "fire", "lamp" }) sound(name, name, 0.001f, 0.5f, R"("loop":true,"max_instances":64)");
	for (int i = 0; i < 1000; ++i) source(w, named(i % 2 == 0 ? "fire" : "lamp"));
	frames(10);
	BOOST_TEST_REQUIRE(audio->stats().sources == 1000u);
	BOOST_TEST_REQUIRE(voices() == 64u);

	constexpr int k_frames = 20;
	const auto begun = std::chrono::steady_clock::now();
	test_util::heap_allocation_counter heap;
	for (int i = 0; i < k_frames; ++i) frame.run(*mgr, *audio, k_frame);
	heap.stop();
	const std::chrono::duration<double, std::micro> spent = std::chrono::steady_clock::now() - begun;
	BOOST_TEST(heap.count() == 0u, test_util::heap_allocation_report());
	BOOST_TEST_MESSAGE("1000 audio sources, 64 voices: " << spent.count() / k_frames << " us a frame, the mixing included");
}
#endif

BOOST_AUTO_TEST_SUITE_END()
