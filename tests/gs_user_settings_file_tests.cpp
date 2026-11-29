#include <boost/test/unit_test.hpp>
#include "test_temp_dir.hpp"
#include <snk/config/cfg_variables.h>
#include <snk/game/gs_settings.h>
#include <snk/game/gs_user_settings_file.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

BOOST_TEST_DONT_PRINT_LOG_VALUE(gs::user_file_state)

// The player's settings file (#1170): what is read from it, what may be set by it, how it is written.
namespace {

namespace fs = std::filesystem;

std::string read_file(const fs::path& path)
{
	std::ifstream in(path, std::ios::binary);
	return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}


struct file_fixture
{
	file_fixture() { cfg::reset_layers_for_tests(); }
	~file_fixture() { cfg::reset_layers_for_tests(); }

	static gs::user_setting_values parse(const std::string& text, gs::user_file_state& state)
	{
		return gs::parse_user_settings(text, "test", nullptr, state);
	}

	static std::string value_of(const gs::user_setting_values& values, const std::string& name)
	{
		const auto found = std::ranges::find_if(values, [&](const auto& entry) { return entry.first == name; });
		return found == values.end() ? std::string{ "<none>" } : found->second;
	}

	test_util::temp_dir dir{ "gs_user_settings" };
	fs::path file() const { return dir.path() / "settings" / "user_settings.json"; }
};

}

BOOST_FIXTURE_TEST_SUITE(GsUserSettingsFileTests, file_fixture)

BOOST_AUTO_TEST_CASE(AValueIsABooleanANumberOrAString_AndKeepsItsText)
{
	gs::user_file_state state;
	const auto values = parse(R"({"__type":"user_settings","__version":1,"values":{
		"game/volume":40,"game/gain":0.35,"game/mute":false,"game/quality":"high","game/code":"007","game/nested/deep":true}})", state);
	BOOST_TEST(state == gs::user_file_state::usable);
	BOOST_TEST(value_of(values, "game/volume") == "40");
	BOOST_TEST(value_of(values, "game/gain") == "0.35");
	BOOST_TEST(value_of(values, "game/mute") == "false");
	BOOST_TEST(value_of(values, "game/quality") == "high");
	BOOST_TEST(value_of(values, "game/code") == "007");
	BOOST_TEST(value_of(values, "game/nested/deep") == "true");
}

BOOST_AUTO_TEST_CASE(WhatIsWrittenIsReadBackWithTheSameText)
{
	const gs::user_setting_values written = { { "game/a", "5" }, { "game/b", "0.1" }, { "game/c", "true" }, { "game/d", "007" },
		{ "game/e", "text with \"quotes\"" }, { "game/f", "1e300" }, { "game/g", "-3" } };
	gs::user_file_state state;
	const auto read = parse(gs::write_user_settings(written), state);
	BOOST_TEST(state == gs::user_file_state::usable);
	for (const auto& [name, text] : written) BOOST_TEST_CONTEXT(name) { BOOST_TEST(value_of(read, name) == text); }
}

BOOST_AUTO_TEST_CASE(ANameOutsideGame_IsIgnored_AndSoIsAValueThatIsNotScalar)
{
	cfg::variable<bool> trust{ "project/trust", false };
	gs::user_file_state state;
	const auto values = parse(R"({"__type":"user_settings","__version":1,"values":{
		"project/trust":true,"engine/audio/master":0.5,"game/list":[1,2],"game/object":{"a":1},"game/nothing":null,"game/ok":1,
		"game/Upper":1,"game/../x":1,"game/":1}})", state);
	BOOST_TEST(values.size() == 1u);
	BOOST_TEST(value_of(values, "game/ok") == "1");
	BOOST_TEST(*trust == false);
}

BOOST_AUTO_TEST_CASE(AnEngineVariableOpenToThePlayer_TakesOnlyItsKind)
{
	cfg::allow_user_setting("engine/test/gain", cfg::user_setting_kind::real);
	cfg::allow_user_setting("engine/test/mute", cfg::user_setting_kind::boolean);
	cfg::variable<float> gain{ "engine/test/gain", 1.0f };
	cfg::variable<bool> mute{ "engine/test/mute", false };
	gs::user_file_state state;
	const auto values = parse(R"({"__type":"user_settings","__version":1,"values":{
		"engine/test/gain":0.5,"engine/test/mute":"yes"}})", state);
	BOOST_TEST(value_of(values, "engine/test/gain") == "0.5");
	BOOST_TEST(value_of(values, "engine/test/mute") == "<none>");

	cfg::set_layer_value(cfg::value_layer::user, "engine/test/gain", value_of(values, "engine/test/gain"));
	BOOST_TEST(*gain == 0.5f);
	BOOST_TEST(!cfg::set_layer_value(cfg::value_layer::user, "engine/audio/not_open", "1"));
}

BOOST_AUTO_TEST_CASE(ANewerFile_IsKept_AndNothingIsWrittenOverIt)
{
	const std::string newer = R"({"__type":"user_settings","__version":99,"values":{"game/a":1}})";
	fs::create_directories(file().parent_path());
	std::ofstream(file(), std::ios::binary) << newer;
	bool keep = false;
	const auto values = gs::load_user_settings(file(), nullptr, keep);
	BOOST_TEST(values.empty());
	BOOST_TEST(keep);

	gs::user_settings service;
	service.set_file(file());
	BOOST_TEST(service.kept());
	cfg::set_layer_value(cfg::value_layer::user, "game/b", "2");
	BOOST_TEST(!service.save_if_changed());
	BOOST_TEST(read_file(file()) == newer);
}

BOOST_AUTO_TEST_CASE(AFileThatIsNotADocument_IsMovedAsideAndANewOneIsWritten)
{
	fs::create_directories(file().parent_path());
	std::ofstream(file(), std::ios::binary) << "this is not json at all";
	gs::user_settings service;
	service.set_file(file());
	BOOST_TEST(!service.kept());
	BOOST_TEST(!fs::exists(file()));
	std::size_t broken = 0;
	for (const auto& entry : fs::directory_iterator(file().parent_path())) {
		if (entry.path().filename().string().find(".broken-") != std::string::npos) ++broken;
	}
	BOOST_TEST(broken == 1u);

	cfg::set_layer_value(cfg::value_layer::user, "game/after", "9");
	BOOST_TEST(service.save_if_changed());
	BOOST_TEST(fs::exists(file()));
}

BOOST_AUTO_TEST_CASE(AFileOver256KiB_IsMovedAside)
{
	fs::create_directories(file().parent_path());
	std::ofstream(file(), std::ios::binary) << std::string(256 * 1024 + 1, ' ');
	bool keep = true;
	const auto values = gs::load_user_settings(file(), nullptr, keep);
	BOOST_TEST(values.empty());
	BOOST_TEST(!keep);
	BOOST_TEST(!fs::exists(file()));
}

BOOST_AUTO_TEST_CASE(ASavedFileHasNoTempFilesLeft_AndTheNextRunReadsIt)
{
	{
		gs::user_settings service;
		service.set_file(file());
		cfg::set_layer_value(cfg::value_layer::user, "game/volume", "55");
		cfg::set_layer_value(cfg::value_layer::user, "game/quality", "high");
		BOOST_TEST(service.save_if_changed());
		BOOST_TEST(service.save_if_changed());
	}
	for (const auto& entry : fs::directory_iterator(file().parent_path())) {
		BOOST_TEST_CONTEXT(entry.path().string()) { BOOST_TEST(entry.path().filename() == file().filename()); }
	}

	cfg::reset_layers_for_tests();
	gs::user_settings next;
	next.set_file(file());
	cfg::variable<int> volume{ "game/volume", 10 };
	BOOST_TEST(*volume == 55);
	BOOST_TEST(cfg::layer_value(cfg::value_layer::user, "game/quality").value_or("") == "high");
}

BOOST_AUTO_TEST_CASE(ALinkAtTheFile_IsNotFollowed)
{
	fs::create_directories(file().parent_path());
	const fs::path target = dir.path() / "elsewhere.json";
	std::ofstream(target, std::ios::binary) << "keep me";
	std::error_code ec;
	fs::create_symlink(target, file(), ec);
	if (ec) {
		BOOST_TEST_MESSAGE("no links here: " << ec.message());
		return;
	}
	BOOST_TEST(!gs::save_user_settings(file(), { { "game/a", "1" } }));
	BOOST_TEST(read_file(target) == "keep me");
}

BOOST_AUTO_TEST_CASE(TheGameSavesItsSettingsThroughItsHandle)
{
	gs::user_settings service;
	service.set_file(file());
	gs::game_settings settings(&service);
	const gs::setting_int volume = settings.declare_int("saved_volume", 10);
	BOOST_TEST(settings.set(volume, 60));
	BOOST_TEST(settings.save());
	BOOST_TEST(read_file(file()).find("\"game/saved_volume\":60") != std::string::npos);

	gs::game_settings without_file;
	BOOST_TEST(!without_file.save());
}

BOOST_AUTO_TEST_SUITE_END()
