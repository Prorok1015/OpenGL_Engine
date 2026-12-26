#include <boost/test/unit_test.hpp>
#include "heap_allocation_counter.hpp"
#include "test_temp_dir.hpp"
#include <snk/common/logger/engine_log_sinks.h>
#include <snk/config/cfg_variables.h>
#include <snk/game/gs_audio_settings.h>
#include <snk/game/gs_game_settings_registry.h>
#include <snk/game/gs_settings.h>
#include <snk/game/gs_user_settings_file.h>
#include <cstddef>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// The volumes of the player (EPIC-75 section 10, #1975): what the engine declares, what it reads of the module's own.

namespace {

float group(const gs::audio_settings& from, aud::category which)
{
	return from.volumes().groups[static_cast<std::size_t>(which)];
}

struct volumes_fixture
{
	volumes_fixture()
	{
		cfg::reset_layers_for_tests();
		sink = engine::add_log_sink([this](std::string_view, engine::log_level level, std::string_view message) {
			if (level >= engine::log_level::warn) lines.emplace_back(message);
		});
	}
	~volumes_fixture()
	{
		unload();
		cfg::reset_layers_for_tests();
	}

	// As gs::game_module_layer does; `own`: what the module declares itself.
	template<class Own>
	gs::game_settings& load(Own&& own, gs::user_settings* file = nullptr)
	{
		unload();
		settings = std::make_unique<gs::game_settings>(file);
		registry.add("game", *settings);
		own(*settings);
		gs::audio_settings::declare(*settings);
		return *settings;
	}
	gs::game_settings& load() { return load([](gs::game_settings&) {}); }
	void unload()
	{
		if (settings) registry.remove(*settings);
		settings.reset();
	}

	const gs::audio_settings& read()
	{
		player.update(registry);
		return player;
	}

	static bool set(gs::game_settings& in, std::string_view name, float value)
	{
		return in.set(gs::setting_float{ gs::find_setting(in, name) }, value);
	}

	std::vector<std::string> lines;
	engine::log_sink_handle sink;
	gs::game_settings_registry registry;
	std::unique_ptr<gs::game_settings> settings;
	gs::audio_settings player;
};

}

BOOST_FIXTURE_TEST_SUITE(GsAudioSettings, volumes_fixture)

BOOST_AUTO_TEST_CASE(TheEngineDeclaresThem_FullAndMutedInTheBackground)
{
	gs::game_settings& game = load();
	BOOST_TEST(game.count() == 6u);
	BOOST_TEST((read().volumes() == aud::player_volumes{}));
	BOOST_TEST(player.mutes_in_background());
	gs::setting_info info;
	BOOST_TEST_REQUIRE(game.describe(gs::find_setting(game, "audio/ui"), info));
	BOOST_TEST((info.kind == gs::setting_kind::real));
	BOOST_TEST(std::string_view(info.label) == "Interface volume");
	BOOST_TEST(std::string_view(info.category) == "audio");
	BOOST_TEST(info.max == 1.0);
	BOOST_TEST(gs::find_setting(game, "audio") == 0u);
	BOOST_TEST(lines.empty());
}

BOOST_AUTO_TEST_CASE(AMenuSetsAVolumeByItsName_AndTheEngineReadsIt)
{
	gs::game_settings& game = load();
	read();
	BOOST_TEST(set(game, "audio/music", 0.5f));
	BOOST_TEST(set(game, "audio/master", 7.f));
	BOOST_TEST(game.set(gs::setting_bool{ gs::find_setting(game, "audio/mute_in_background") }, false));
	BOOST_TEST(group(read(), aud::category::music) == 0.5f);
	BOOST_TEST(player.volumes().master == 1.f);
	BOOST_TEST(group(player, aud::category::voice) == 1.f);
	BOOST_TEST(!player.mutes_in_background());
	BOOST_TEST(game.reset(gs::find_setting(game, "audio/music")));
	BOOST_TEST(group(read(), aud::category::music) == 1.f);
}

BOOST_AUTO_TEST_CASE(WhatTheModuleDeclaredItself_IsReadByItsRange)
{
	gs::game_settings& game = load([](gs::game_settings& own) {
		own.declare_int("audio/master", 50, { .label = "Lautstaerke", .min = 0, .max = 100 });
		own.declare_float("audio/sfx", -30.f, { .min = -60.0, .max = 0.0 });
		own.declare_float("audio/voice", 0.8f, { .min = 0.0, .max = 1.0 });
		own.declare_bool("audio/mute_in_background", false);
	});
	BOOST_TEST(game.count() == 6u);
	BOOST_TEST(read().volumes().master == 0.5f);
	BOOST_TEST(group(player, aud::category::sfx) == 0.5f);
	BOOST_TEST(group(player, aud::category::voice) == 0.8f);
	BOOST_TEST(group(player, aud::category::ui) == 1.f);
	BOOST_TEST(!player.mutes_in_background());
	gs::setting_info info;
	BOOST_TEST_REQUIRE(game.describe(gs::find_setting(game, "audio/master"), info));
	BOOST_TEST(std::string_view(info.label) == "Lautstaerke");
	BOOST_TEST(lines.empty());
}

BOOST_AUTO_TEST_CASE(OnesOfAnotherKind_AreWarnedAboutOnce_AndNotRead)
{
	load([](gs::game_settings& own) {
		own.declare_float("audio/master", 0.f);
		own.declare_bool("audio/music", false);
		own.declare_text("audio/sfx", "0");
		own.declare_int("audio/mute_in_background", 0);
	});
	for (int i = 0; i < 3; ++i) read();
	BOOST_TEST((player.volumes() == aud::player_volumes{}));
	BOOST_TEST(player.mutes_in_background());
	BOOST_TEST_REQUIRE(lines.size() == 4u);
	BOOST_TEST(lines[0].find("'audio/master' of the game is no number with a range") != std::string::npos);
	BOOST_TEST(lines[3].find("'audio/mute_in_background' of the game is no bool") != std::string::npos);
}

// The engine declared the names when the module loaded: there is never a second setting of one name.
BOOST_AUTO_TEST_CASE(AModuleThatDeclaresOneWhileTheGameRuns_GetsTheEnginesOrARefusal)
{
	gs::game_settings& game = load();
	const gs::setting_float same = game.declare_float("audio/music", 0.3f, { .min = 0.0, .max = 10.0 });
	BOOST_TEST(same.id == gs::find_setting(game, "audio/music"));
	BOOST_TEST(same.get() == 1.f);
	BOOST_TEST_REQUIRE(lines.size() == 1u);
	BOOST_TEST(lines[0].find("the first declaration stays") != std::string::npos);
	BOOST_TEST(game.set(same, 5.f));
	BOOST_TEST(same.get() == 1.f);

	const gs::setting_int other = game.declare_int("audio/music", 30, { .min = 0, .max = 100 });
	BOOST_TEST(!other.valid());
	BOOST_TEST_REQUIRE(lines.size() == 2u);
	BOOST_TEST(lines[1].find("'audio/music' refused: the name is declared with another kind") != std::string::npos);
	BOOST_TEST(game.count() == 6u);
}

BOOST_AUTO_TEST_CASE(WhileTheModuleIsReloaded_TheVolumesStay)
{
	BOOST_TEST(set(load(), "audio/master", 0.25f));
	BOOST_TEST(read().volumes().master == 0.25f);
	unload();
	BOOST_TEST(read().volumes().master == 0.25f);
	// The player's choice is of the configuration, not of the module.
	load();
	BOOST_TEST(read().volumes().master == 0.25f);
	BOOST_TEST(set(*settings, "audio/master", 0.75f));
	BOOST_TEST(read().volumes().master == 0.75f);
}

BOOST_AUTO_TEST_CASE(TheChoiceIsInThePlayersFile_AndTheCommandLineIsStronger)
{
	test_util::temp_dir dir{ "gs_audio_settings" };
	const std::filesystem::path file = dir.path() / "settings" / "user_settings.json";
	{
		gs::user_settings service;
		service.set_file(file);
		gs::game_settings& game = load([](gs::game_settings&) {}, &service);
		BOOST_TEST(set(game, "audio/music", 0.5f));
		BOOST_TEST(game.save());
		unload();
	}
	cfg::reset_layers_for_tests();
	gs::user_settings next;
	next.set_file(file);
	load([](gs::game_settings&) {}, &next);
	BOOST_TEST(group(read(), aud::category::music) == 0.5f);
	BOOST_TEST(player.volumes().master == 1.f);
	cfg::set_variable("game/audio/music", "0.125");
	BOOST_TEST(group(read(), aud::category::music) == 0.125f);
	BOOST_TEST(set(*settings, "audio/music", 1.f));
	BOOST_TEST(group(read(), aud::category::music) == 0.125f);
	unload();
}

#if SNK_TEST_COUNTS_HEAP
BOOST_AUTO_TEST_CASE(AFrameWithoutAChange_TakesNothingFromTheHeap)
{
	load();
	read();
	test_util::heap_allocation_counter heap;
	for (int i = 0; i < 10; ++i) read();
	heap.stop();
	BOOST_TEST(heap.count() == 0u, test_util::heap_allocation_report());
}
#endif

BOOST_AUTO_TEST_SUITE_END()
