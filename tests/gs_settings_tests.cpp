#include <boost/test/unit_test.hpp>
#include <snk/common/logger/engine_log_sinks.h>
#include <snk/config/cfg_api.h>
#include <snk/config/cfg_variables.h>
#include <snk/game/gs_game_settings_registry.h>
#include <snk/game/gs_settings.h>
#include "test_temp_dir.hpp"
#include <filesystem>
#include <format>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

// The settings of a game (#1170): variables under game/ that the engine owns, declared through gs::game_settings.

namespace {

struct settings_fixture
{
	settings_fixture() { cfg::reset_layers_for_tests(); }
	~settings_fixture() { cfg::reset_layers_for_tests(); }

	static bool load(const char* yaml) { return cfg::load_config_text(yaml, std::filesystem::path{}); }

	cfg::config_view view;
};

}

BOOST_FIXTURE_TEST_SUITE(GsSettingsTests, settings_fixture)

BOOST_AUTO_TEST_CASE(ASettingIsAVariableUnderGame_AndTheCommandLineOverridesIt)
{
	cfg::set_variable("game/mouse_sensitivity", "3.5");
	gs::game_settings settings;
	const gs::setting_float sensitivity = settings.declare_float("mouse_sensitivity", 1.0f);
	BOOST_REQUIRE(sensitivity.valid());
	BOOST_TEST(sensitivity.get() == 3.5f);
	BOOST_TEST(view.has("game/mouse_sensitivity"));
	BOOST_TEST(!view.has("mouse_sensitivity"));

	BOOST_TEST(settings.set(sensitivity, 2.0f));
	BOOST_TEST(sensitivity.get() == 3.5f);
	BOOST_TEST(*cfg::layer_value(cfg::value_layer::user, "game/mouse_sensitivity") == "2");
}

BOOST_AUTO_TEST_CASE(TheLayersOrderIsDefaultProjectPlayerCommandLine)
{
	BOOST_TEST(load("game:\n  volume: 40\n"));
	gs::game_settings settings;
	const gs::setting_int volume = settings.declare_int("volume", 10);
	BOOST_TEST(volume.get() == 40);
	BOOST_TEST(settings.set(volume, 55));
	BOOST_TEST(volume.get() == 55);
	cfg::set_variable("game/volume", "70");
	BOOST_TEST(volume.get() == 70);
	BOOST_TEST(settings.reset(volume.id));
	BOOST_TEST(volume.get() == 70);
}

// #1902: the game host's own switches are under game/ too.
BOOST_AUTO_TEST_CASE(AModuleCannotTakeTheNameOfASwitchOfTheHost)
{
	gs::game_settings settings;
	std::vector<std::string> errors;
	const engine::log_sink_handle sink = engine::add_log_sink([&errors](std::string_view, engine::log_level level, std::string_view message) {
		if (level == engine::log_level::error) errors.emplace_back(message);
	});
	BOOST_TEST(!settings.declare_text("start_level", "res://levels/a.desc").valid());
	BOOST_TEST(!settings.declare_bool("exit_after_level_loaded", true).valid());
	BOOST_REQUIRE(errors.size() == 2u);
	BOOST_TEST(errors[0].find("'start_level' refused") != std::string::npos);
	BOOST_TEST(errors[1].find("'exit_after_level_loaded' refused") != std::string::npos);
	BOOST_TEST(settings.count() == 0u);
	BOOST_TEST(settings.declare_text("menu/start_level", "a").valid());
}

BOOST_AUTO_TEST_CASE(AModuleCannotNameAVariableOutsideGame)
{
	gs::game_settings settings;
	for (const char* bad : { "", "/x", "x/", "a//b", "../x", "Upper", "with space", "dot.name", "a-b" }) {
		BOOST_TEST_CONTEXT(bad) {
			BOOST_TEST(!gs::game_settings::name_problem(bad).empty());
			BOOST_TEST(!settings.declare_bool(bad, true).valid());
		}
	}
	BOOST_TEST(!settings.declare_int(std::string(gs::game_settings::k_max_name_bytes + 1, 'a'), 1).valid());
	BOOST_TEST(gs::game_settings::name_problem("audio/music_volume").empty());

	cfg::variable<bool> trust{ "project/trust", false };
	const gs::setting_bool inside = settings.declare_bool("project/trust", true);
	BOOST_TEST(inside.valid());
	BOOST_TEST(view.has("game/project/trust"));
	BOOST_TEST(settings.set(inside, true));
	BOOST_TEST(*trust == false);
}

BOOST_AUTO_TEST_CASE(ADeclarationTwiceGivesTheFirstSetting_AnotherKindIsRefused)
{
	gs::game_settings settings;
	const gs::setting_int first = settings.declare_int("same", 1);
	const gs::setting_int again = settings.declare_int("same", 99);
	BOOST_TEST(first.id == again.id);
	BOOST_TEST(first.value == again.value);
	BOOST_TEST(first.get() == 1);
	BOOST_TEST(!settings.declare_float("same", 1.0f).valid());
	BOOST_TEST(!settings.declare_text("same", "").valid());
}

BOOST_AUTO_TEST_CASE(ANumberIsClampedIntoItsRange_AndATextTakesOnlyItsOptions)
{
	gs::game_settings settings;
	gs::setting_meta range;
	range.min = 0.0;
	range.max = 100.0;
	const gs::setting_int volume = settings.declare_int("range_volume", 10, range);
	BOOST_TEST(settings.set(volume, 500));
	BOOST_TEST(volume.get() == 100);
	BOOST_TEST(settings.set(volume, -5));
	BOOST_TEST(volume.get() == 0);

	const char* choices[] = { "low", "high" };
	gs::setting_meta options;
	options.options = choices;
	options.option_count = 2;
	const gs::setting_text quality = settings.declare_text("quality", "low", options);
	BOOST_TEST(settings.set(quality, "high"));
	BOOST_TEST(!settings.set(quality, "ultra"));
	char buffer[16] = {};
	BOOST_TEST(settings.copy_text(quality, buffer, sizeof(buffer)) == 4u);
	BOOST_TEST(std::string(buffer) == "high");
	char tiny[3] = {};
	BOOST_TEST(settings.copy_text(quality, tiny, sizeof(tiny)) == 4u);
	BOOST_TEST(std::string(tiny) == "hi");
	BOOST_TEST(settings.copy_text(quality, nullptr, 4) == 4u);
}

BOOST_AUTO_TEST_CASE(WhenTheSettingsGo_TheVariablesGo_AndTheNextOnesGetThePlayersValues)
{
	{
		gs::game_settings settings;
		const gs::setting_float gain = settings.declare_float("gain", 1.0f);
		BOOST_TEST(settings.set(gain, 4.0f));
		BOOST_TEST(view.has("game/gain"));
	}
	BOOST_TEST(!view.has("game/gain"));

	gs::game_settings reloaded;
	const gs::setting_float gain = reloaded.declare_float("gain", 2.0f);
	BOOST_TEST(gain.get() == 4.0f);
	BOOST_TEST(reloaded.reset(gain.id));
	BOOST_TEST(gain.get() == 2.0f);
}

BOOST_AUTO_TEST_CASE(TheCountIsTheNumberOfDeclaredSettings_AndTheirIdsAreOneToCount)
{
	gs::game_settings settings;
	BOOST_TEST(settings.count() == 0u);
	const gs::setting_int first = settings.declare_int("first", 1);
	const gs::setting_bool second = settings.declare_bool("second", true);
	BOOST_TEST(settings.declare_int("first", 5).id == first.id);
	BOOST_TEST(!settings.declare_int("bad name", 1).valid());
	BOOST_TEST(settings.count() == 2u);
	for (std::uint32_t id = 1; id <= settings.count(); ++id) {
		gs::setting_info info;
		BOOST_TEST(settings.describe(id, info));
	}
	BOOST_TEST(first.id == 1u);
	BOOST_TEST(second.id == 2u);
}

BOOST_AUTO_TEST_CASE(TheRegistryFindsTheSettingsOfAModuleByName_AndForgetsThemWhenRemoved)
{
	gs::game_settings_registry registry;
	gs::game_settings one;
	gs::game_settings other;
	BOOST_TEST(registry.find("game") == nullptr);
	registry.add("game", one);
	registry.add("extra", other);
	BOOST_TEST(registry.find("game") == &one);
	BOOST_TEST((registry.modules() == std::vector<std::string>{ "game", "extra" }));

	registry.add("game", other);
	BOOST_TEST(registry.find("game") == &other);
	BOOST_TEST(registry.modules().size() == 2u);

	const std::uint64_t before = registry.revision();
	registry.remove(other);
	BOOST_TEST(registry.revision() > before);
	BOOST_TEST(registry.find("game") == nullptr);
	BOOST_TEST(registry.find("extra") == nullptr);
	BOOST_TEST(registry.modules().empty());
	registry.remove(one);
}

BOOST_AUTO_TEST_CASE(AHandleThatIsNotThere_ChangesNothing)
{
	gs::game_settings settings;
	BOOST_TEST(!settings.set(gs::setting_int{}, 1));
	BOOST_TEST(!settings.set(gs::setting_bool{ 99, nullptr }, true));
	BOOST_TEST(!settings.reset(0));
	BOOST_TEST(!settings.reset(5));
	const gs::setting_int kind = settings.declare_int("kind", 1);
	BOOST_TEST(!settings.set(gs::setting_float{ kind.id, nullptr }, 1.0f));
}

BOOST_AUTO_TEST_CASE(EveryLayerIsCheckedByTheRulesOfTheSetting)
{
	BOOST_TEST(load("game:\n  checked_volume: 250\n  checked_mode: ultra\n  checked_gain: nan\n"));
	cfg::set_variable("game/checked_other", "9999");

	gs::game_settings settings;
	gs::setting_meta range;
	range.min = 0.0;
	range.max = 100.0;
	const gs::setting_int volume = settings.declare_int("checked_volume", 10, range);
	BOOST_TEST(volume.get() == 100);
	const gs::setting_int other = settings.declare_int("checked_other", 10, range);
	BOOST_TEST(other.get() == 100);
	const gs::setting_float gain = settings.declare_float("checked_gain", 0.5f);
	BOOST_TEST(gain.get() == 0.5f);

	const char* choices[] = { "low", "high" };
	gs::setting_meta options;
	options.options = choices;
	options.option_count = 2;
	const gs::setting_text mode = settings.declare_text("checked_mode", "low", options);
	char buffer[8] = {};
	settings.copy_text(mode, buffer, sizeof(buffer));
	BOOST_TEST(std::string(buffer) == "low");

	const gs::setting_int late = settings.declare_int("checked_default", 500, range);
	BOOST_TEST(late.get() == 100);
}

BOOST_AUTO_TEST_CASE(ANumberThatIsNotFinite_IsRefusedAndStoresNothing)
{
	gs::game_settings settings;
	const gs::setting_float gain = settings.declare_float("finite_gain", 1.0f);
	BOOST_TEST(!settings.set(gain, std::numeric_limits<float>::quiet_NaN()));
	BOOST_TEST(!settings.set(gain, std::numeric_limits<float>::infinity()));
	BOOST_TEST(!cfg::layer_value(cfg::value_layer::user, "game/finite_gain").has_value());
	BOOST_TEST(gain.get() == 1.0f);
}

BOOST_AUTO_TEST_CASE(AMetaThatDoesNotFitTheType_RefusesTheDeclaration)
{
	gs::game_settings settings;
	gs::setting_meta fractional;
	fractional.min = 0.5;
	fractional.max = 10.0;
	BOOST_TEST(!settings.declare_int("meta_fractional", 1, fractional).valid());
	gs::setting_meta huge;
	huge.min = 0.0;
	huge.max = 1.0e12;
	BOOST_TEST(!settings.declare_int("meta_huge", 1, huge).valid());
	gs::setting_meta nan;
	nan.min = std::numeric_limits<double>::quiet_NaN();
	BOOST_TEST(!settings.declare_float("meta_nan", 1.0f, nan).valid());
	BOOST_TEST(settings.declare_float("meta_fractional_ok", 1.0f, fractional).valid());
}

BOOST_AUTO_TEST_CASE(CopyTextTellsTheLengthWithoutABuffer_AndTheCommandLinePinIsShown)
{
	cfg::set_variable("game/pinned_name", "from the command line");
	gs::game_settings settings;
	const gs::setting_text name = settings.declare_text("pinned_name", "x");
	BOOST_TEST(settings.copy_text(name, nullptr, 0) == 21u);
	BOOST_TEST(settings.pinned_by_command_line(name.id));
	const gs::setting_text free_name = settings.declare_text("free_name", "x");
	BOOST_TEST(!settings.pinned_by_command_line(free_name.id));
}

BOOST_AUTO_TEST_CASE(AHandleThatWasNotDeclared_IsNotValid_AndReadsAsZeroWithoutAsserts)
{
	const gs::setting_int none;
	BOOST_TEST(!none.valid());
#ifdef NDEBUG
	BOOST_TEST(none.get() == 0);
#endif
}

BOOST_AUTO_TEST_CASE(ReservedWordsAndFlagsOfTheMetaMustBeZero)
{
	gs::game_settings settings;
	gs::setting_meta word;
	word.reserved[2] = 1;
	BOOST_TEST(!settings.declare_int("reserved_word", 1, word).valid());
	gs::setting_meta flag;
	flag.flags = 4;
	BOOST_TEST(!settings.declare_bool("reserved_flag", true, flag).valid());
	BOOST_TEST(settings.declare_bool("reserved_ok", true).valid());
}

BOOST_AUTO_TEST_CASE(AFloatRangeBeyondTheFloatsIsRefused)
{
	gs::game_settings settings;
	gs::setting_meta wide;
	wide.min = -1.0e300;
	wide.max = 1.0e300;
	BOOST_TEST(!settings.declare_float("float_wide", 0.0f, wide).valid());
	gs::setting_meta edge;
	edge.min = -static_cast<double>(std::numeric_limits<float>::max());
	edge.max = static_cast<double>(std::numeric_limits<float>::max());
	BOOST_TEST(settings.declare_float("float_edge", 0.0f, edge).valid());
}

BOOST_AUTO_TEST_CASE(ASubnormalFloat_ThatTheVariableCannotReadBack_IsNotStored)
{
	gs::game_settings settings;
	const gs::setting_float tiny = settings.declare_float("subnormal", 1.0f);
	const float subnormal = std::numeric_limits<float>::denorm_min();
	const bool stored = settings.set(tiny, subnormal);
	BOOST_TEST(stored == cfg::layer_value(cfg::value_layer::user, "game/subnormal").has_value());
	if (stored) BOOST_TEST(tiny.get() == subnormal);
	else BOOST_TEST(tiny.get() == 1.0f);
}

BOOST_AUTO_TEST_CASE(TooManySettingsAreRefused)
{
	gs::game_settings settings;
	for (std::size_t i = 0; i < gs::game_settings::k_max_settings; ++i) {
		BOOST_REQUIRE(settings.declare_int(std::format("many/s{}", i), 0).valid());
	}
	BOOST_TEST(!settings.declare_int("many/one_more", 0).valid());
	BOOST_TEST(settings.declare_int("many/s0", 0).valid());
}

BOOST_AUTO_TEST_CASE(TheMainThreadTheHostBoundIsTheOneThatMayDeclare)
{
	cfg::bind_main_thread();
	gs::game_settings settings;
	BOOST_TEST(settings.declare_int("bound_thread", 1).valid());
	char buffer[4] = {};
	BOOST_TEST(settings.copy_text(gs::setting_text{}, buffer, sizeof(buffer)) == 0u);
}

BOOST_AUTO_TEST_CASE(ADifferentStepIsAnotherDeclaration_TheFirstStays)
{
	gs::game_settings settings;
	gs::setting_meta first;
	first.step = 1.0;
	gs::setting_meta second;
	second.step = 5.0;
	const gs::setting_int a = settings.declare_int("stepped", 1, first);
	const gs::setting_int b = settings.declare_int("stepped", 1, second);
	BOOST_TEST(a.id == b.id);
}

// #1531: a player's text the setting refuses leaves the project's value, and a project file read again shows; a
// clamped one is taken, so it still hides the project.
BOOST_AUTO_TEST_CASE(ARefusedPlayerText_LetsAProjectFileReadAgainShow_AClampedOneDoesNot)
{
	test_util::temp_dir dir{ "gs_settings_refused_user" };
	const auto file = dir.write("config.yaml", "game:\n  masked: 40\n  clamped: 40\n");
	BOOST_TEST(cfg::load_config_file(file));
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/masked", "abc"));
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/clamped", "500"));

	gs::game_settings settings;
	gs::setting_meta range;
	range.min = 0.0;
	range.max = 100.0;
	const gs::setting_int masked = settings.declare_int("masked", 10, range);
	const gs::setting_int clamped = settings.declare_int("clamped", 10, range);
	BOOST_TEST(masked.get() == 40);
	BOOST_TEST(clamped.get() == 100);

	dir.write("config.yaml", "game:\n  masked: 60\n  clamped: 60\n");
	BOOST_TEST(cfg::load_config_file(file));
	BOOST_TEST(masked.get() == 60);
	BOOST_TEST(clamped.get() == 100);
}

BOOST_AUTO_TEST_CASE(ATextOutsideTheOptions_AndANaN_AreRefused_AndLeaveTheProjectsValue)
{
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::project, "game/refused_mode", "high"));
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/refused_mode", "ultra"));
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::project, "game/refused_gain", "0.25"));
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/refused_gain", "nan"));

	gs::game_settings settings;
	const char* choices[] = { "low", "high" };
	gs::setting_meta options;
	options.options = choices;
	options.option_count = 2;
	const gs::setting_text mode = settings.declare_text("refused_mode", "low", options);
	const gs::setting_float gain = settings.declare_float("refused_gain", 0.5f);
	const auto text_of = [&] {
		char buffer[16] = {};
		settings.copy_text(mode, buffer, sizeof(buffer));
		return std::string(buffer);
	};
	BOOST_TEST(text_of() == "high");
	BOOST_TEST(gain.get() == 0.25f);

	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::project, "game/refused_mode", "low"));
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::project, "game/refused_gain", "0.75"));
	BOOST_TEST(text_of() == "low");
	BOOST_TEST(gain.get() == 0.75f);
}

BOOST_AUTO_TEST_SUITE_END()
