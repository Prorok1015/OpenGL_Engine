#include <boost/test/unit_test.hpp>
#include "aud_test_ear.hpp"
#include "sound_desk.h"
#include "test_scene_env.hpp"
#include <snk/audio/aud_audio_system.h>
#include <snk/audio/aud_sound_resource.h>
#include <snk/config/cfg_variables.h>
#include <snk/game/gs_audio_frame_stage.h>
#include <snk/game/gs_audio_settings.h>
#include <snk/game/gs_settings.h>
#include <snk/input/inp_action_state.h>
#include <snk/resource/resolvers/res_vfs_resolver.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_hot_reload_manager.h>
#include <snk/scene/scn_input_actions_desc.h>
#include <boost/json/parse.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// The sandbox's sound level of code (#1977), with the files and the keys of the project.

namespace {

namespace fs = std::filesystem;

constexpr float k_frame = 0.02f;

struct desk_fixture : test_util::scene_env
{
	desk_fixture()
		: hot(std::make_shared<scn::hot_reload_manager>(*assembler, *rs))
		, mgr(std::make_unique<scn::context_manager>(*rs, *assembler, systems, hot))
	{
		cfg::reset_layers_for_tests();
		const fs::path res_root = fs::path(SNK_TEST_PROJECT_DIR) / "res";
		rs->unregistrate_resolver(res::tag::default_protocol());
		rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ res_root });
		aud::register_sound_descs(*descs);
		aud::register_sound_support(*rs, *descs);
		// The files are read on a thread the frames of a test do not wait for. Held: the cache keeps nothing by itself.
		for (const std::string_view name : { "tune", "march", "knock" }) {
			loaded.push_back(require_loaded<aud::sound_resource>(res::tag{ std::format("res://sounds/{}.sound.desc", name) }));
			BOOST_REQUIRE_MESSAGE(loaded.back().is_ready() && !loaded.back().has_error(), name);
		}
		audio = std::make_unique<aud::audio_system>(*rs, tasks);
		audio->set_output(std::make_unique<test_util::ear>(heard));

		std::ifstream file(res_root / "input/actions.desc", std::ios::binary);
		const std::string text{ std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>() };
		scn::input_actions_desc actions;
		actions.deserialize(*descs, boost::json::parse(text).as_object());
		map.map = std::make_shared<const inp::action_map>(scn::build_action_map(actions));

		gs::audio_settings::declare(settings);
		sandbox::register_sound_desk_system(systems, settings);
		mgr->create_set("play");
		world = &mgr->create_context("play", "w", scn::context_kind::runtime, { sandbox::k_sound_desk_system }).state();
	}

	~desk_fixture()
	{
		audio.reset();
		mgr.reset();
		loaded.clear();
		aud::unregister_sound_support(*rs);
		aud::unregister_sound_descs(*descs);
		rs->unregistrate_resolver(res::tag::default_protocol());
		cfg::reset_layers_for_tests();
	}

	void frames(int count, const inp::action_injection& keys = {})
	{
		for (int i = 0; i < count; ++i) {
			state.update(map, {}, {}, nullptr, nullptr, nullptr, i == 0 ? &keys : nullptr);
			world->ctx().insert_or_assign(state);
			mgr->update(std::chrono::duration<float>(k_frame));
			pump();
			frame.run(*mgr, audio.get(), k_frame);
		}
	}

	void press(std::string_view name)
	{
		const auto& known = map.map->actions();
		const auto action = std::ranges::find_if(known, [name](const auto& item) { return item.name == name; });
		BOOST_REQUIRE_MESSAGE(action != known.end(), "the project has no action " << name);
		const auto id = static_cast<inp::action_id>(action - known.begin());
		frames(5, { .edges = { { id, inp::action_edge::pressed }, { id, inp::action_edge::released } } });
	}

	std::string music_volume() const
	{
		std::array<char, 32> text{};
		settings.copy_value(gs::find_setting(settings, "audio/music"), text.data(), text.size());
		return text.data();
	}

	std::shared_ptr<scn::hot_reload_manager> hot;
	ecs::system_factory systems;
	gs::game_settings settings;
	std::unique_ptr<scn::context_manager> mgr;
	std::vector<res::res_handle<aud::sound_resource>> loaded;
	std::unique_ptr<aud::audio_system> audio;
	gs::audio_frame frame;
	inp::action_map_ref map;
	inp::action_state state;
	entt::registry* world = nullptr;
	float heard = 0.f;
};

}

BOOST_FIXTURE_TEST_SUITE(SandboxSoundDesk, desk_fixture)

BOOST_AUTO_TEST_CASE(TheFirstTunePlays_AndAnotherTakesItsPlace)
{
	frames(5);
	BOOST_TEST(audio->stats().music == 1u);
	press("NextTune");
	press("NextTune");
	BOOST_TEST(audio->stats().music == 1u);
	frames(110);
	BOOST_TEST(audio->stats().music == 1u);
	BOOST_TEST(audio->stats().music_fading == 0u);
	BOOST_TEST(audio->starts()[static_cast<std::size_t>(aud::category::music)] == 3u);

	press("Silence");
	frames(110);
	BOOST_TEST(audio->stats().music == 0u);
	press("NextTune");
	BOOST_TEST(audio->stats().music == 1u);
}

BOOST_AUTO_TEST_CASE(EachPressOfTheSpaceBar_IsASound)
{
	frames(5);
	press("Jump");
	press("Jump");
	BOOST_TEST(audio->starts()[static_cast<std::size_t>(aud::category::sfx)] == 2u);
	BOOST_TEST(audio->stats().voices == 2u);
}

BOOST_AUTO_TEST_CASE(TheArrows_MoveTheVolumeOfTheMusic_WithinItsRange)
{
	frames(5);
	press("MusicLouder");
	BOOST_TEST(std::stof(music_volume()) == 1.f);
	press("MusicQuieter");
	press("MusicQuieter");
	BOOST_TEST(std::abs(std::stof(music_volume()) - 0.8f) < 1e-4f);
	for (int i = 0; i < 12; ++i) press("MusicQuieter");
	BOOST_TEST(std::stof(music_volume()) == 0.f);
}

BOOST_AUTO_TEST_SUITE_END()
