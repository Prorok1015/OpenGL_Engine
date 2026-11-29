#include <boost/test/unit_test.hpp>
#include <snk/config/cfg_api.h>
#include <snk/config/cfg_variables.h>
#include <snk/game/gs_settings.h>
#include <filesystem>
#include <memory>
#include <string>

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

BOOST_AUTO_TEST_CASE(ADeclarationTwiceGivesTheSameSetting_AnotherKindIsRefused)
{
	gs::game_settings settings;
	const gs::setting_int first = settings.declare_int("same", 1);
	const gs::setting_int again = settings.declare_int("same", 99);
	BOOST_TEST(first.id == again.id);
	BOOST_TEST(first.value == again.value);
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
	BOOST_TEST(settings.copy_text(quality, nullptr, 4) == 0u);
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

BOOST_AUTO_TEST_SUITE_END()
