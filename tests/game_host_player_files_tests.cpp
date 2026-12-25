#include <boost/test/unit_test.hpp>
#include "game_host_module.h"
#include "test_module_env.hpp"
#include "test_temp_dir.hpp"
#include <snk/application/app_frame_stage.h>
#include <snk/config/cfg_api.h>
#include <snk/config/cfg_variables.h>
#include <snk/game/gs_input_actions.h>
#include <snk/game/gs_player_bindings.h>
#include <snk/game/gs_saves.h>
#include <snk/game/gs_settings.h>
#include <snk/game/gs_user_settings_file.h>
#include <snk/input/inp_actions.h>
#include <snk/input/inp_events.hpp>
#include <snk/resource/res_mount_table.h>
#include <snk/resource/res_save_service.h>
#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// What the player chose in a shipped game is there in the next run (#1902, #1910): the host names the files below
// user://.
namespace {

namespace fs = std::filesystem;
using KB = core::inp::KEYBOARD_BUTTONS;

constexpr const char* ACTIONS = R"json({"__type":"input_actions_desc","__version":1,"actions":[
	{"name":"Jump","bindings":[{"key":"SPACE"}]}]})json";

struct module_view
{
	gs::player_bindings* bindings = nullptr;
	gs::game_settings* settings = nullptr;
	gs::saves* saves = nullptr;
	gs::setting_int volume;
};

class choosing_module final : public gs::game_module
{
public:
	explicit choosing_module(module_view& view) : m_view(view) {}
	std::string_view name() const override { return "choosing_game"; }
	std::vector<std::string_view> depends_on() const override { return {}; }

protected:
	void register_content(scn::scene_layer&, ds::app_data_storage& data) override
	{
		m_view.bindings = &data.require<gs::player_bindings>();
		m_view.settings = &data.require<gs::game_settings>();
		m_view.saves = &data.require<gs::saves>();
		m_view.volume = m_view.settings->declare_int("host_volume", 10);
	}

private:
	module_view& m_view;
};

// One run of a shipped game: the engine's services, the host's module, then the game's.
struct game_run : test_util::module_env
{
	explicit game_run(const fs::path& user)
	{
		cfg::reset_layers_for_tests();
		BOOST_REQUIRE(rs->add_mount(res::mount{ res::tag::user, { user }, res::mount_access::read_write }));
		app::register_core_frame_stages(root.construct<app::frame_stage_registry>());
		root.construct<res::save_service>(tasks, *rs);
		root.construct<gs::saves>(root.require<res::save_service>());
		root.construct<gs::input_actions>(*rs).set_desc_system(descs.get());
		root.construct<gs::player_bindings>(root.require<gs::input_actions>());
		root.construct<gs::user_settings>(descs.get());
		host.register_services(root);
		host.initialize_services(root);
		loader.load(std::make_unique<choosing_module>(view), root);

		const res::tag tag = put("actions.desc", ACTIONS);
		auto& actions = root.require<gs::input_actions>();
		actions.update(tag.view(), "Game");
		pump();
		actions.update(tag.view(), "Game");
		BOOST_REQUIRE(view.bindings->map());
	}

	~game_run()
	{
		loader.unload("choosing_game", root);
		host.shutdown_services(root);
		root.destruct<gs::user_settings>();
		cfg::reset_layers_for_tests();
	}

	bool jump_is(KB key) const
	{
		const auto map = view.bindings->map();
		return map->find(map->id("Jump"))->bindings == std::vector<inp::action_binding>{ key };
	}
	std::string volume() const
	{
		char text[16] = {};
		view.settings->copy_value(view.volume.id, text, sizeof(text));
		return text;
	}

	snk::game_host::game_host_module host;
	module_view view;
};

std::string read_file(const fs::path& path)
{
	std::ifstream in(path, std::ios::binary);
	return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}

struct player_fixture
{
	fs::path settings_file() const { return user.path() / "settings" / "user_settings.json"; }
	fs::path bindings_folder() const { return user.path() / "settings" / "input_bindings"; }
	fs::path bindings_file() const
	{
		const std::vector<fs::path> files = files_of(bindings_folder());
		BOOST_REQUIRE(files.size() == 1u);
		return files.front();
	}
	static std::vector<fs::path> files_of(const fs::path& folder)
	{
		std::vector<fs::path> files;
		for (const auto& entry : fs::recursive_directory_iterator(folder)) {
			if (entry.is_regular_file()) files.push_back(entry.path());
		}
		std::ranges::sort(files);
		return files;
	}

	// A run in which the player binds Jump to K and sets the volume to 60.
	void play_and_choose()
	{
		game_run run(user.path());
		BOOST_TEST(run.view.bindings->rebind("Jump", 0, KB::K, false).ok());
		BOOST_TEST(run.view.bindings->saved());
		BOOST_TEST(run.view.settings->set(run.view.volume, 60));
		BOOST_TEST(run.view.settings->save());
	}

	void replace_both_files(const std::string& bindings, const std::string& settings)
	{
		std::ofstream(bindings_file(), std::ios::binary | std::ios::trunc) << bindings;
		std::ofstream(settings_file(), std::ios::binary | std::ios::trunc) << settings;
	}

	test_util::temp_dir user{ "game_host_player_files" };
};

}

BOOST_FIXTURE_TEST_SUITE(GameHostPlayerFiles, player_fixture)

BOOST_AUTO_TEST_CASE(WhatOneRunChose_TheNextRunStartsWith)
{
	play_and_choose();
	BOOST_TEST(fs::exists(settings_file()));

	game_run next(user.path());
	BOOST_TEST(next.jump_is(KB::K));
	BOOST_TEST(next.volume() == "60");
}

BOOST_AUTO_TEST_CASE(ASettingTheGameDidNotSave_IsWrittenWhenTheRunEnds)
{
	{
		game_run run(user.path());
		BOOST_TEST(run.view.settings->set(run.view.volume, 70));
	}
	game_run next(user.path());
	BOOST_TEST(next.volume() == "70");
}

BOOST_AUTO_TEST_CASE(FilesOfANewerBuild_LeaveTheProjectsValues_AndAreNeverWrittenOver)
{
	play_and_choose();
	const std::string newer_bindings =
		R"({"__type":"user_input_bindings","__version":99,"actions":[{"name":"Jump","bindings":[{"key":"Q"}]}]})";
	const std::string newer_settings = R"({"__type":"user_settings","__version":99,"values":{"game/host_volume":80}})";
	const fs::path bindings = bindings_file();
	replace_both_files(newer_bindings, newer_settings);
	{
		game_run run(user.path());
		BOOST_TEST(run.jump_is(KB::SPACE));
		BOOST_TEST(run.volume() == "10");

		BOOST_TEST(run.view.bindings->rebind("Jump", 0, KB::K, false).ok());
		BOOST_TEST(!run.view.bindings->saved());
		BOOST_TEST(run.view.settings->set(run.view.volume, 60));
		BOOST_TEST(!run.view.settings->save());
	}
	BOOST_TEST(read_file(bindings) == newer_bindings);
	BOOST_TEST(read_file(settings_file()) == newer_settings);
}

BOOST_AUTO_TEST_CASE(DamagedFiles_LeaveTheProjectsValues_AndAreKeptAside)
{
	play_and_choose();
	const std::string cut = R"({"__type":"user_)";
	replace_both_files(cut, cut);
	{
		game_run run(user.path());
		BOOST_TEST(run.jump_is(KB::SPACE));
		BOOST_TEST(run.volume() == "10");
		BOOST_TEST(run.view.bindings->rebind("Jump", 0, KB::K, false).ok());
		BOOST_TEST(run.view.bindings->saved());
	}
	std::size_t kept = 0;
	for (const fs::path& file : files_of(user.path() / "settings")) {
		if (file.filename().string().find(".broken-") == std::string::npos) continue;
		BOOST_TEST(read_file(file) == cut);
		++kept;
	}
	BOOST_TEST(kept == 2u);
}

BOOST_AUTO_TEST_CASE(ThePlayersFile_CannotSetTheSwitchesOfTheHost_AndSetStillDoes)
{
	fs::create_directories(settings_file().parent_path());
	std::ofstream(settings_file(), std::ios::binary) << R"({"__type":"user_settings","__version":1,"values":{)"
		R"("game/exit_after_level_loaded":true,"game/start_level":"res://levels/other.desc","game/host_volume":30}})";

	game_run run(user.path());
	const cfg::config_view values;
	BOOST_TEST(values.value("game/exit_after_level_loaded").value_or("none") == "false");
	BOOST_TEST(values.value("game/start_level").value_or("none") == "");
	BOOST_TEST(run.volume() == "30");

	BOOST_TEST(run.view.settings->set(run.view.volume, 60));
	BOOST_TEST(run.view.settings->save());
	const std::string saved = read_file(settings_file());
	BOOST_TEST(saved.find(R"("game/exit_after_level_loaded":true)") != std::string::npos);
	BOOST_TEST(saved.find(R"("game/start_level":"res://levels/other.desc")") != std::string::npos);
	BOOST_TEST(saved.find(R"("game/host_volume":60)") != std::string::npos);

	cfg::set_variable("game/start_level", "res://levels/asked.desc");
	BOOST_TEST(values.value("game/start_level").value_or("none") == "res://levels/asked.desc");
	cfg::set_variable("game/start_level", "");
}

BOOST_AUTO_TEST_CASE(NoSaveOfTheGame_ReachesTheFilesOfTheHost)
{
	play_and_choose();
	const std::vector<fs::path> before = files_of(user.path() / "settings");
	const std::string settings = read_file(settings_file());

	game_run run(user.path());
	for (const char* slot : { "settings", "settings/user_settings", "settings/input_bindings/a" }) {
		const gs::save_ticket ticket = run.view.saves->save(slot, "five", 4, 1);
		run.pump();
		gs::save_outcome outcome;
		BOOST_REQUIRE(run.view.saves->poll_save(ticket, outcome));
		BOOST_TEST((outcome.status == gs::save_state::ok), slot);
	}
	for (const char* slot : { "../settings/user_settings", "../settings/input_bindings/a", "/settings" }) {
		BOOST_TEST(!res::save_service::slot_problem(slot).empty(), slot);
	}
	BOOST_TEST((files_of(user.path() / "settings") == before));
	BOOST_TEST(read_file(settings_file()) == settings);
}

BOOST_AUTO_TEST_SUITE_END()
