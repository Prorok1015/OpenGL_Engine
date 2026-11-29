#include <boost/test/unit_test.hpp>
#include <snk/config/cfg_api.h>
#include <snk/config/cfg_variables.h>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

BOOST_TEST_DONT_PRINT_LOG_VALUE(cfg::value_layer)

// The layers of a game variable's value (#1170): default, project (config files), player, --set. Kept by name, so a variable
// made after the files and the command line were read (a game module's) still gets them.

namespace {

using strings = std::vector<std::string>;

struct layers_fixture
{
	layers_fixture() { cfg::reset_layers_for_tests(); }
	~layers_fixture() { cfg::reset_layers_for_tests(); }

	static bool load(const char* yaml) { return cfg::load_config_text(yaml, std::filesystem::path{}); }
};

}

BOOST_FIXTURE_TEST_SUITE(CfgLayersTests, layers_fixture)

BOOST_AUTO_TEST_CASE(AValueReadBeforeTheVariableExists_ReachesItWhenItRegisters)
{
	BOOST_TEST(load("game:\n  sensitivity: 2.5\n  nested:\n    volume: 7\n"));
	cfg::set_variable("game/music", "11");

	cfg::variable<float> sensitivity{ "game/sensitivity", 1.0f };
	cfg::variable<int> volume{ "game/nested/volume", 3 };
	cfg::variable<int> music{ "game/music", 0 };

	BOOST_TEST(*sensitivity == 2.5f);
	BOOST_TEST(*volume == 7);
	BOOST_TEST(*music == 11);
}

BOOST_AUTO_TEST_CASE(TheLayersStackInOrder_DefaultProjectPlayerCommandLine)
{
	cfg::variable<int> v{ "game/order", 1 };
	BOOST_TEST(*v == 1);

	BOOST_TEST(load("game:\n  order: 2\n"));
	BOOST_TEST(*v == 2);
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/order", "3"));
	BOOST_TEST(*v == 3);
	cfg::set_variable("game/order", "4");
	BOOST_TEST(*v == 4);

	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/order", "5"));
	BOOST_TEST(*v == 4);
	BOOST_TEST(*cfg::layer_value(cfg::value_layer::user, "game/order") == "5");
	BOOST_TEST(*cfg::layer_value(cfg::value_layer::cli, "game/order") == "4");
}

BOOST_AUTO_TEST_CASE(AFileLoadedAfterTheCommandLine_DoesNotPutItsValueOverIt)
{
	cfg::variable<int> v{ "game/late_file", 1 };
	cfg::set_variable("game/late_file", "9");
	BOOST_TEST(load("game:\n  late_file: 2\n"));
	BOOST_TEST(*v == 9);
}

BOOST_AUTO_TEST_CASE(ClearingALayer_FallsBackToTheOnesBelow_AndToTheDefaultAtLast)
{
	cfg::variable<int> v{ "game/clear", 10 };
	BOOST_TEST(load("game:\n  clear: 20\n"));
	cfg::set_layer_value(cfg::value_layer::user, "game/clear", "30");
	BOOST_TEST(*v == 30);

	BOOST_TEST(cfg::clear_layer_value(cfg::value_layer::user, "game/clear"));
	BOOST_TEST(*v == 20);
	BOOST_TEST(cfg::clear_layer_value(cfg::value_layer::project, "game/clear"));
	BOOST_TEST(*v == 10);
	BOOST_TEST(!cfg::clear_layer_value(cfg::value_layer::project, "game/clear"));
	BOOST_TEST(!cfg::layer_value(cfg::value_layer::project, "game/clear").has_value());
}

BOOST_AUTO_TEST_CASE(AVariableMadeAgainAfterItWasGone_GetsTheLayersAndWhatThePlayerChangedWhileItWasAway)
{
	{
		cfg::variable<float> first{ "game/reload", 1.0f };
		BOOST_TEST(load("game:\n  reload: 2\n"));
		cfg::set_layer_value(cfg::value_layer::user, "game/reload", "3");
		BOOST_TEST(*first == 3.0f);
	}
	cfg::set_layer_value(cfg::value_layer::user, "game/reload", "4");

	cfg::variable<float> again{ "game/reload", 1.0f };
	BOOST_TEST(*again == 4.0f);
	cfg::clear_layer_value(cfg::value_layer::user, "game/reload");
	BOOST_TEST(*again == 2.0f);
}

BOOST_AUTO_TEST_CASE(OnlyGameNamesKeepLayers_AnyOtherValueForAMissingVariableIsDropped)
{
	BOOST_TEST(load("cfglayers:\n  other: 5\n"));
	cfg::set_variable("cfglayers/cli", "6");
	BOOST_TEST(!cfg::set_layer_value(cfg::value_layer::user, "cfglayers/other", "7"));
	BOOST_TEST(!cfg::set_layer_value(cfg::value_layer::user, "project/trust", "true"));
	BOOST_TEST(!cfg::set_layer_value(cfg::value_layer::user, "game/", "1"));

	cfg::variable<int> other{ "cfglayers/other", 1 };
	cfg::variable<int> cli{ "cfglayers/cli", 1 };
	BOOST_TEST(*other == 1);
	BOOST_TEST(*cli == 1);
}

BOOST_AUTO_TEST_CASE(AListAndAPathKeepTheirKind)
{
	BOOST_TEST(cfg::load_config_text("game:\n  tags: [a, b]\n  folder: sub\n", std::filesystem::path{ "base" }));
	cfg::variable<strings> tags{ "game/tags", strings{ "default" } };
	cfg::variable<std::filesystem::path> folder{ "game/folder", std::filesystem::path{} };
	BOOST_TEST((*tags == strings{ "a", "b" }));
	BOOST_TEST(folder->generic_string() == "base/sub");

	cfg::set_variable("game/tags", "[x, y, z]");
	BOOST_TEST((*tags == strings{ "x", "y", "z" }));
	cfg::set_variable("game/late_list", "[p, q]");
	cfg::variable<strings> late{ "game/late_list", strings{} };
	BOOST_TEST((*late == strings{ "p", "q" }));
}

BOOST_AUTO_TEST_CASE(TwoVariablesOfOneName_BothTakeTheLayers)
{
	cfg::variable<int> a{ "game/twin", 1 };
	cfg::variable<int> b{ "game/twin", 2 };
	cfg::set_layer_value(cfg::value_layer::user, "game/twin", "8");
	BOOST_TEST(*a == 8);
	BOOST_TEST(*b == 8);
}

BOOST_AUTO_TEST_SUITE_END()
