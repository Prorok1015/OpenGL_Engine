#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include <snk/config/cfg_variables.h>
#include <snk/desc/desc_system.h>
#include <snk/game/gs_settings.h>
#include <snk/game/gs_user_settings_file.h>
#include <boost/json.hpp>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

BOOST_TEST_DONT_PRINT_LOG_VALUE(gs::user_file_state)
BOOST_TEST_DONT_PRINT_LOG_VALUE(cfg::user_setting_kind)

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

	static gs::user_settings_document parse(const std::string& text, gs::user_file_state& state)
	{
		return gs::parse_user_settings(text, "test", nullptr, state);
	}

	static std::string value_of(const gs::user_setting_values& values, const std::string& name)
	{
		const auto found = std::ranges::find_if(values, [&](const auto& entry) { return entry.name == name; });
		return found == values.end() ? std::string{ "<none>" } : found->text;
	}

	void write_file(const std::string& text) const
	{
		fs::create_directories(file().parent_path());
		std::ofstream(file(), std::ios::binary | std::ios::trunc) << text;
	}

	test_util::temp_dir dir{ "gs_user_settings" };
	fs::path file() const { return dir.path() / "settings" / "user_settings.json"; }
};

}

BOOST_FIXTURE_TEST_SUITE(GsUserSettingsFileTests, file_fixture)

BOOST_AUTO_TEST_CASE(AValueIsABooleanANumberOrAString_AndKeepsItsText_AndABomIsSkipped)
{
	gs::user_file_state state;
	const auto document = parse(std::string("\xEF\xBB\xBF") + R"({"__type":"user_settings","__version":1,"values":{
		"game/volume":40,"game/gain":0.35,"game/mute":false,"game/quality":"high","game/code":"007","game/nested/deep":true}})", state);
	BOOST_TEST(state == gs::user_file_state::usable);
	BOOST_TEST(value_of(document.values, "game/volume") == "40");
	BOOST_TEST(value_of(document.values, "game/gain") == "0.35");
	BOOST_TEST(value_of(document.values, "game/mute") == "false");
	BOOST_TEST(value_of(document.values, "game/quality") == "high");
	BOOST_TEST(value_of(document.values, "game/code") == "007");
	BOOST_TEST(value_of(document.values, "game/nested/deep") == "true");
}

BOOST_AUTO_TEST_CASE(AValueIsWrittenAsTheJsonTypeOfItsKind_AndReadsBackTheSame)
{
	using kind = cfg::user_setting_kind;
	gs::user_settings_document written;
	written.values = { { "game/a", "5", kind::integer }, { "game/b", "0.1", kind::real }, { "game/c", "true", kind::boolean },
		{ "game/d", "007", kind::text }, { "game/e", "12", kind::text }, { "game/f", "true", kind::text },
		{ "game/g", "text with \"quotes\"", kind::text }, { "game/h", "-3", std::nullopt } };
	const std::string text = gs::write_user_settings(written);
	BOOST_TEST(text.find("\"game/e\":\"12\"") != std::string::npos);
	BOOST_TEST(text.find("\"game/f\":\"true\"") != std::string::npos);
	BOOST_TEST(text.find("\"game/a\":5") != std::string::npos);
	gs::user_file_state state;
	const auto read = parse(text, state);
	BOOST_TEST(state == gs::user_file_state::usable);
	for (const auto& entry : written.values) BOOST_TEST_CONTEXT(entry.name) { BOOST_TEST(value_of(read.values, entry.name) == entry.text); }
	BOOST_TEST(*std::ranges::find_if(read.values, [](const auto& e) { return e.name == "game/e"; })->kind == kind::text);
}

BOOST_AUTO_TEST_CASE(ATextThatTheFileWouldRefuseToRead_IsNotWritten)
{
	BOOST_TEST(gs::user_setting_text_problem("fine").empty());
	BOOST_TEST(!gs::user_setting_text_problem("\xFF\xFE").empty());
	BOOST_TEST(!gs::user_setting_text_problem("\xC3").empty());
	BOOST_TEST(!gs::user_setting_text_problem(std::string(gs::k_max_user_setting_text_bytes + 1, 'a')).empty());
	BOOST_TEST(gs::user_setting_text_problem("caf\xC3\xA9").empty());

	gs::user_settings_document document;
	document.values = { { "game/bad", "\xFF", cfg::user_setting_kind::text }, { "game/good", "ok", cfg::user_setting_kind::text } };
	gs::user_file_state state;
	const auto read = parse(gs::write_user_settings(document), state);
	BOOST_TEST(state == gs::user_file_state::usable);
	BOOST_TEST(value_of(read.values, "game/bad") == "<none>");
	BOOST_TEST(value_of(read.values, "game/good") == "ok");

	gs::game_settings settings;
	const gs::setting_text name = settings.declare_text("player_name", "x");
	BOOST_TEST(!settings.set(name, "\xFF\xFE"));
	BOOST_TEST(!settings.set(name, std::string(gs::k_max_user_setting_text_bytes + 1, 'a')));
	BOOST_TEST(!cfg::layer_value(cfg::value_layer::user, "game/player_name").has_value());
	BOOST_TEST(settings.set(name, "caf\xC3\xA9"));
}

BOOST_AUTO_TEST_CASE(AFileOver256KiBAsAWholeIsNotWritten)
{
	gs::user_settings_document document;
	for (int i = 0; i < 400; ++i) {
		document.values.push_back({ "game/big_" + std::to_string(i), std::string(gs::k_max_user_setting_text_bytes, 'x'), cfg::user_setting_kind::text });
	}
	BOOST_TEST(!gs::save_user_settings(file(), document));
	BOOST_TEST(!fs::exists(file()));
}

BOOST_AUTO_TEST_CASE(ANameOutsideGame_IsIgnoredAndKept_AndSoIsAValueThatIsNotScalar)
{
	cfg::variable<bool> trust{ "project/trust", false };
	gs::user_file_state state;
	const auto document = parse(R"({"__type":"user_settings","__version":1,"values":{
		"project/trust":true,"engine/audio/master":0.5,"game/list":[1,2],"game/object":{"a":1},"game/nothing":null,"game/ok":1,
		"game/Upper":1,"game/../x":1,"game/":1}})", state);
	BOOST_TEST(document.values.size() == 1u);
	BOOST_TEST(value_of(document.values, "game/ok") == "1");
	BOOST_TEST(document.kept.size() == 8u);
	BOOST_TEST(*trust == false);
}

BOOST_AUTO_TEST_CASE(TheFileCannotSetProjectTrust_NotThroughTheServiceEither)
{
	write_file(R"({"__type":"user_settings","__version":1,"values":{"project/trust":true,"game/ok":1}})");
	cfg::variable<bool> trust{ "project/trust", false };
	gs::user_settings service;
	service.set_file(file());
	BOOST_TEST(*trust == false);
	BOOST_TEST(!cfg::set_layer_value(cfg::value_layer::user, "project/trust", "true"));
	BOOST_TEST(cfg::layer_value(cfg::value_layer::user, "game/ok").value_or("") == "1");
}

BOOST_AUTO_TEST_CASE(AnEngineVariableOpenToThePlayer_TakesOnlyItsKind)
{
	cfg::allow_user_setting("engine/test/gain", cfg::user_setting_kind::real);
	cfg::allow_user_setting("engine/test/mute", cfg::user_setting_kind::boolean);
	cfg::variable<float> gain{ "engine/test/gain", 1.0f };
	cfg::variable<bool> mute{ "engine/test/mute", false };
	gs::user_file_state state;
	const auto document = parse(R"({"__type":"user_settings","__version":1,"values":{
		"engine/test/gain":0.5,"engine/test/mute":"yes"}})", state);
	BOOST_TEST(value_of(document.values, "engine/test/gain") == "0.5");
	BOOST_TEST(value_of(document.values, "engine/test/mute") == "<none>");
	BOOST_TEST(document.kept.size() == 1u);
}

BOOST_AUTO_TEST_CASE(MoreThan1024Values_AreReadOnlyToTheLimit_AndTheRestIsKept)
{
	boost::json::object values;
	for (int i = 0; i < 1100; ++i) values["game/v" + std::to_string(i)] = i;
	boost::json::object root;
	root["__type"] = "user_settings";
	root["__version"] = 1;
	root["values"] = std::move(values);
	gs::user_file_state state;
	const auto document = parse(boost::json::serialize(root), state);
	BOOST_TEST(document.values.size() == 1024u);
	BOOST_TEST(document.kept.size() == 76u);
}

BOOST_AUTO_TEST_CASE(TheValuesAreWrittenBeforeTheEntriesThatAreKept_SoTheReadLimitNeverPushesOneOut)
{
	gs::user_settings_document document;
	for (int i = 0; i < 1024; ++i) document.values.push_back({ "game/v" + std::to_string(i), std::to_string(i), cfg::user_setting_kind::integer });
	for (int i = 0; i < 5; ++i) document.kept.push_back({ "engine/future/k" + std::to_string(i), "1" });
	gs::user_file_state state;
	const auto read = parse(gs::write_user_settings(document), state);
	BOOST_TEST(read.values.size() == 1024u);
	BOOST_TEST(read.kept.size() == 5u);
}

BOOST_AUTO_TEST_CASE(TheWarningAboutAFileThatIsKept_IsGivenOncePerSession)
{
	write_file(R"({"__type":"user_settings","__version":99,"values":{}})");
	gs::user_settings service;
	service.set_file(file());
	cfg::set_layer_value(cfg::value_layer::user, "game/x", "1");
	BOOST_TEST(!service.save_if_changed());
	cfg::set_layer_value(cfg::value_layer::user, "game/x", "2");
	BOOST_TEST(!service.save_if_changed());
}

BOOST_AUTO_TEST_CASE(AnOlderFileGoesThroughTheMigrationSteps_AndTheVersionWrittenMustBeWhereTheyLead)
{
	test_util::scene_env env;
	BOOST_TEST(gs::user_settings_version_problem(*env.descs).empty());
	env.descs->register_migration("user_settings", 1, [](boost::json::object& document) {
		boost::json::object& values = document["values"].as_object();
		if (const auto* old = values.if_contains("game/old_name")) {
			const boost::json::value moved = *old;
			values.erase("game/old_name");
			values["game/new_name"] = moved;
		}
	});
	const std::string problem = gs::user_settings_version_problem(*env.descs);
	BOOST_TEST(problem.find("written at version 1") != std::string::npos, problem);
	BOOST_TEST(problem.find("lead to version 2") != std::string::npos, problem);

	gs::user_file_state state;
	const auto document = gs::parse_user_settings(R"({"__type":"user_settings","__version":1,"values":{"game/old_name":7}})", "test", &*env.descs, state);
	BOOST_TEST(state == gs::user_file_state::usable);
	BOOST_TEST(value_of(document.values, "game/new_name") == "7");
	BOOST_TEST(value_of(document.values, "game/old_name") == "<none>");
}

BOOST_AUTO_TEST_CASE(ANewerFile_IsKept_AndNothingIsWrittenOverIt)
{
	const std::string newer = R"({"__type":"user_settings","__version":99,"values":{"game/a":1}})";
	write_file(newer);
	bool keep = false;
	const auto document = gs::load_user_settings(file(), nullptr, keep);
	BOOST_TEST(document.values.empty());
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
	write_file("this is not json at all");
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
	write_file(std::string(256 * 1024 + 1, ' '));
	bool keep = true;
	const auto document = gs::load_user_settings(file(), nullptr, keep);
	BOOST_TEST(document.values.empty());
	BOOST_TEST(!keep);
	BOOST_TEST(!fs::exists(file()));
}

BOOST_AUTO_TEST_CASE(AFolderWhereTheFileShouldBe_IsLeftAlone)
{
	fs::create_directories(file());
	bool keep = false;
	const auto document = gs::load_user_settings(file(), nullptr, keep);
	BOOST_TEST(document.values.empty());
	BOOST_TEST(keep);
	BOOST_TEST(fs::is_directory(file()));
}

BOOST_AUTO_TEST_CASE(ASavedFileHasNoTempFilesLeft_AndTheNextRunReadsIt)
{
	{
		gs::user_settings service;
		service.set_file(file());
		cfg::note_value_kind("game/quality", cfg::user_setting_kind::text);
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

BOOST_AUTO_TEST_CASE(WhatTheCommandLinePinsIsNotInTheFile)
{
	cfg::set_variable("game/pinned_in_file", "9");
	gs::user_settings service;
	service.set_file(file());
	gs::game_settings settings(&service);
	const gs::setting_int pinned = settings.declare_int("pinned_in_file", 1);
	const gs::setting_int free_one = settings.declare_int("free_in_file", 1);
	BOOST_TEST(settings.set(free_one, 4));
	BOOST_TEST(settings.save());
	const std::string text = read_file(file());
	BOOST_TEST(text.find("game/free_in_file") != std::string::npos);
	BOOST_TEST(text.find("pinned_in_file") == std::string::npos);
	BOOST_TEST(pinned.get() == 9);
}

BOOST_AUTO_TEST_CASE(TwoInstances_ASaveOnlyPutsThisSessionsChangesOverWhatIsOnDisk)
{
	write_file(R"({"__type":"user_settings","__version":1,"values":{"game/shared":1,"game/other_instance":2}})");
	gs::user_settings service;
	service.set_file(file());
	cfg::set_layer_value(cfg::value_layer::user, "game/mine", "3");

	write_file(R"({"__type":"user_settings","__version":1,"values":{"game/shared":1,"game/other_instance":20,"game/added_elsewhere":4}})");
	BOOST_TEST(service.save_if_changed());
	gs::user_file_state state;
	const auto document = parse(read_file(file()), state);
	BOOST_TEST(value_of(document.values, "game/mine") == "3");
	BOOST_TEST(value_of(document.values, "game/other_instance") == "20");
	BOOST_TEST(value_of(document.values, "game/added_elsewhere") == "4");
	BOOST_TEST(value_of(document.values, "game/shared") == "1");

	cfg::clear_layer_value(cfg::value_layer::user, "game/mine");
	BOOST_TEST(service.save_if_changed());
	BOOST_TEST(value_of(parse(read_file(file()), state).values, "game/mine") == "<none>");
}

BOOST_AUTO_TEST_CASE(AnEntryThisBuildDoesNotUse_StaysInTheFileAfterASave)
{
	write_file(R"({"__type":"user_settings","__version":1,"values":{"engine/future/thing":{"a":[1,2]},"game/known":1}})");
	gs::user_settings service;
	service.set_file(file());
	cfg::set_layer_value(cfg::value_layer::user, "game/known", "2");
	BOOST_TEST(service.save_if_changed());
	const std::string text = read_file(file());
	BOOST_TEST(text.find("\"engine/future/thing\":{\"a\":[1,2]}") != std::string::npos);
	BOOST_TEST(text.find("\"game/known\":2") != std::string::npos);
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
	gs::user_settings_document document;
	document.values = { { "game/a", "1", std::nullopt } };
	BOOST_TEST(!gs::save_user_settings(file(), document));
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

// #1910: a host that names no file must not tell the game that the player's change is on disk.
BOOST_AUTO_TEST_CASE(WithoutAFile_ASaveWithAChangeIsFalse_AndNothingToSaveIsTrue)
{
	gs::user_settings service;
	gs::game_settings settings(&service);
	const gs::setting_int volume = settings.declare_int("unsaved_volume", 10);
	BOOST_TEST(settings.save());
	BOOST_TEST(settings.set(volume, 60));
	BOOST_TEST(!settings.save());
	BOOST_TEST(!settings.save());
}

BOOST_AUTO_TEST_SUITE_END()
