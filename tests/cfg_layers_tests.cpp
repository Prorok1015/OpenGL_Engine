#include <boost/test/unit_test.hpp>
#include <snk/config/cfg_api.h>
#include <snk/config/cfg_variables.h>
#include "test_temp_dir.hpp"
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

BOOST_TEST_DONT_PRINT_LOG_VALUE(cfg::value_layer)
BOOST_TEST_DONT_PRINT_LOG_VALUE(cfg::user_setting_kind)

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

BOOST_AUTO_TEST_CASE(ACodeReloadWithAnotherDefault_ResetsToTheNewOne)
{
	{
		cfg::variable<float> first{ "game/speed", 1.0f };
	}
	cfg::variable<float> second{ "game/speed", 5.0f };
	cfg::set_layer_value(cfg::value_layer::user, "game/speed", "9");
	BOOST_TEST(*second == 9.0f);
	cfg::clear_layer_value(cfg::value_layer::user, "game/speed");
	BOOST_TEST(*second == 5.0f);
}

BOOST_AUTO_TEST_CASE(TheDefaultIsRestoredExactly_NotThroughItsText)
{
	cfg::variable<float> tiny{ "game/tiny", 1e-7f };
	cfg::variable<float> third{ "game/third", 1.0f / 3.0f };
	cfg::set_layer_value(cfg::value_layer::project, "game/tiny", "2");
	cfg::set_layer_value(cfg::value_layer::project, "game/third", "2");
	cfg::clear_layer_value(cfg::value_layer::project, "game/tiny");
	cfg::clear_layer_value(cfg::value_layer::project, "game/third");
	BOOST_TEST(*tiny == 1e-7f);
	BOOST_TEST(*third == 1.0f / 3.0f);
}

BOOST_AUTO_TEST_CASE(TwoVariablesOfOneNameKeepTheirOwnDefaults)
{
	cfg::variable<int> a{ "game/pair", 1 };
	cfg::variable<int> b{ "game/pair", 2 };
	cfg::set_layer_value(cfg::value_layer::user, "game/pair", "8");
	cfg::clear_layer_value(cfg::value_layer::user, "game/pair");
	BOOST_TEST(*a == 1);
	BOOST_TEST(*b == 2);
}

BOOST_AUTO_TEST_CASE(AValueTheCodeSet_StaysWhileWhatWinsDoesNotChange)
{
	cfg::variable<int> v{ "game/held", 1 };
	cfg::set_variable("game/held", "9");
	*v = 42;

	cfg::set_layer_value(cfg::value_layer::user, "game/held", "5");
	BOOST_TEST(*v == 42);
	cfg::set_variable("game/held", "9");
	BOOST_TEST(*v == 42);
	cfg::clear_layer_value(cfg::value_layer::user, "game/held");
	BOOST_TEST(*v == 42);

	cfg::set_variable("game/held", "10");
	BOOST_TEST(*v == 10);
}

BOOST_AUTO_TEST_CASE(ANameNobodyRegistered_IsReportedOnce)
{
	cfg::set_variable("game/typo", "1");
	BOOST_TEST((cfg::unused_layer_names() == strings{ "game/typo" }));
	cfg::variable<int> known{ "game/known", 0 };
	cfg::set_variable("game/known", "2");
	BOOST_TEST((cfg::unused_layer_names() == strings{ "game/typo" }));
	cfg::warn_unused_layers();
	cfg::warn_unused_layers();
	cfg::variable<int> typo{ "game/typo", 0 };
	BOOST_TEST(cfg::unused_layer_names().empty());
}

BOOST_AUTO_TEST_CASE(ATextTheVariableDoesNotTake_IsWarnedAboutOncePerValue)
{
	BOOST_TEST(load("game:\n  number: abc\n"));
	{
		cfg::variable<int> first{ "game/number", 3 };
		BOOST_TEST(*first == 3);
	}
	BOOST_TEST(cfg::wrong_kind_warnings_for_tests() == 1u);
	{
		cfg::variable<int> again{ "game/number", 4 };
		BOOST_TEST(*again == 4);
		cfg::set_layer_value(cfg::value_layer::user, "game/number", "5");
		cfg::clear_layer_value(cfg::value_layer::user, "game/number");
	}
	BOOST_TEST(cfg::wrong_kind_warnings_for_tests() == 1u);
	cfg::variable<std::string> text{ "game/number", "x" };
	BOOST_TEST(*text == "abc");
	BOOST_TEST(cfg::wrong_kind_warnings_for_tests() == 1u);
}

BOOST_AUTO_TEST_CASE(AConfigFileReadAgain_ReplacesTheProjectLayer_AndATouchedValueStaysWhenItIsTheSame)
{
	test_util::temp_dir dir{ "cfg_layers_reload" };
	const auto file = dir.write("config.yaml", "game:\n  keep: 2\n  gone: 3\n");
	cfg::variable<int> keep{ "game/keep", 1 };
	cfg::variable<int> gone{ "game/gone", 1 };
	BOOST_TEST(cfg::load_config_file(file));
	BOOST_TEST(*keep == 2);
	BOOST_TEST(*gone == 3);

	*keep = 77;
	BOOST_TEST(cfg::load_config_file(file));
	BOOST_TEST(*keep == 77);

	dir.write("config.yaml", "game:\n  keep: 2\n");
	BOOST_TEST(cfg::load_config_file(file));
	BOOST_TEST(*keep == 77);
	BOOST_TEST(*gone == 1);
	BOOST_TEST(!cfg::layer_value(cfg::value_layer::project, "game/gone").has_value());

	dir.write("config.yaml", "game:\n  keep: [unclosed\n");
	BOOST_TEST(!cfg::load_config_file(file));
	BOOST_TEST(*keep == 77);
	BOOST_TEST(cfg::layer_value(cfg::value_layer::project, "game/keep").has_value());
}

BOOST_AUTO_TEST_CASE(AProjectValueSetByCode_IsNotTheFilesToClear)
{
	test_util::temp_dir dir{ "cfg_layers_set_project" };
	const auto file = dir.write("config.yaml", "game:\n  other: 1\n");
	cfg::variable<int> set_by_code{ "game/by_code", 1 };
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::project, "game/by_code", "5"));
	BOOST_TEST(cfg::load_config_file(file));
	BOOST_TEST(*set_by_code == 5);
}

BOOST_AUTO_TEST_CASE(TheSameTextFromAnotherLayer_DoesNotTouchAValueTheCodeSet)
{
	cfg::variable<int> v{ "game/same_text", 1 };
	BOOST_TEST(cfg::load_config_text("game:\n  same_text: 2\n", std::filesystem::path{ "somewhere" }));
	*v = 42;
	cfg::set_variable("game/same_text", "2");
	BOOST_TEST(*v == 42);
}

// #1531: a text a variable does not take is not what wins: the layer below it decides, and a change there shows.
BOOST_AUTO_TEST_CASE(ARefusedPlayerText_DoesNotHideAProjectFileReadAgain)
{
	test_util::temp_dir dir{ "cfg_layers_refused_user" };
	const auto file = dir.write("config.yaml", "game:\n  refused_user: 40\n");
	cfg::variable<int> v{ "game/refused_user", 1 };
	BOOST_TEST(cfg::load_config_file(file));
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/refused_user", "abc"));
	BOOST_TEST(*v == 40);

	dir.write("config.yaml", "game:\n  refused_user: 60\n");
	BOOST_TEST(cfg::load_config_file(file));
	BOOST_TEST(*v == 60);
	BOOST_TEST(*cfg::layer_value(cfg::value_layer::user, "game/refused_user") == "abc");

	BOOST_TEST(cfg::clear_layer_value(cfg::value_layer::project, "game/refused_user"));
	BOOST_TEST(*v == 1);
}

BOOST_AUTO_TEST_CASE(ARefusedCommandLineText_DoesNotHideThePlayersValue)
{
	cfg::variable<int> v{ "game/refused_cli", 1 };
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/refused_cli", "5"));
	cfg::set_variable("game/refused_cli", "1.5");
	BOOST_TEST(*v == 5);

	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/refused_cli", "6"));
	BOOST_TEST(*v == 6);
}

BOOST_AUTO_TEST_CASE(ATextRefusedBeforeTheVariableRegistered_DoesNotHideTheLayerBelow)
{
	BOOST_TEST(load("game:\n  refused_early: 40\n"));
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/refused_early", "abc"));
	cfg::variable<int> v{ "game/refused_early", 1 };
	BOOST_TEST(*v == 40);

	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::project, "game/refused_early", "60"));
	BOOST_TEST(*v == 60);
}

BOOST_AUTO_TEST_CASE(ATakenPlayerText_StillHidesTheProject_AndTheValueTheCodeSetStays)
{
	cfg::variable<int> v{ "game/taken_user", 1 };
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::project, "game/taken_user", "40"));
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/taken_user", "50"));
	*v = 42;
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::project, "game/taken_user", "60"));
	BOOST_TEST(*v == 42);
}

BOOST_AUTO_TEST_CASE(TheSameRefusedTextAgain_DoesNotTouchAValueTheCodeSet)
{
	cfg::variable<int> v{ "game/refused_again", 1 };
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::project, "game/refused_again", "40"));
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/refused_again", "abc"));
	*v = 42;
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/refused_again", "abc"));
	BOOST_TEST(*v == 42);
}

// Review of #1540: a mark of a refused text is per name, so one variable refusing it must not keep it from another.
BOOST_AUTO_TEST_CASE(ATextOneVariableRefusesAndAnotherTakes_GoesFromBothWhenItsLayerIsCleared)
{
	cfg::variable<int> number{ "game/shared", 1 };
	cfg::variable<std::string> text{ "game/shared", "default" };
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::project, "game/shared", "p"));
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/shared", "abc"));
	BOOST_TEST(*text == "abc");
	BOOST_TEST(*number == 1);

	BOOST_TEST(cfg::clear_layer_value(cfg::value_layer::user, "game/shared"));
	BOOST_TEST(*text == "p");
	BOOST_TEST(*number == 1);
}

BOOST_AUTO_TEST_CASE(AVariableOfAnotherType_DoesNotInheritTheRefusalsOfTheOneThatWent)
{
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::project, "game/retyped", "p"));
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/retyped", "abc"));
	{
		cfg::variable<int> number{ "game/retyped", 1 };
		BOOST_TEST(*number == 1);
	}
	cfg::variable<std::string> text{ "game/retyped", "default" };
	BOOST_TEST(*text == "abc");
	*text = "set by code";
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::project, "game/retyped", "q"));
	BOOST_TEST(*text == "set by code");
}

BOOST_AUTO_TEST_CASE(ARefusedPlayerText_ReplacedByATakenOne_OrCleared_GivesTheRightValue)
{
	cfg::variable<int> v{ "game/refused_then", 1 };
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::project, "game/refused_then", "40"));
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/refused_then", "abc"));
	BOOST_TEST(*v == 40);
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/refused_then", "50"));
	BOOST_TEST(*v == 50);
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/refused_then", "abc"));
	BOOST_TEST(*v == 40);
	BOOST_TEST(cfg::clear_layer_value(cfg::value_layer::user, "game/refused_then"));
	BOOST_TEST(*v == 40);
	BOOST_TEST(cfg::clear_layer_value(cfg::value_layer::project, "game/refused_then"));
	BOOST_TEST(*v == 1);
}

BOOST_AUTO_TEST_CASE(AListForAScalar_AndAScalarForAList_AreRefused_AndLeaveTheLayerBelow)
{
	test_util::temp_dir dir{ "cfg_layers_refused_kinds" };
	const auto file = dir.write("config.yaml", "game:\n  list_for_int: [1, 2]\n  scalar_for_list: [a, b]\n");
	cfg::variable<int> number{ "game/list_for_int", 1 };
	cfg::variable<std::vector<std::string>> list{ "game/scalar_for_list", strings{} };
	BOOST_TEST(cfg::load_config_file(file));
	BOOST_TEST(*number == 1);
	BOOST_TEST((*list == strings{ "a", "b" }));

	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/list_for_int", "5"));
	BOOST_TEST(*number == 5);
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/scalar_for_list", "abc"));
	BOOST_TEST((*list == strings{ "a", "b" }));

	dir.write("config.yaml", "game:\n  list_for_int: [1, 2]\n  scalar_for_list: [c]\n");
	BOOST_TEST(cfg::load_config_file(file));
	BOOST_TEST((*list == strings{ "c" }));
}

BOOST_AUTO_TEST_CASE(ABadCommandLineList_DoesNotHideTheProjectsList)
{
	test_util::temp_dir dir{ "cfg_layers_bad_cli_list" };
	const auto file = dir.write("config.yaml", "game:\n  cli_list: [a]\n");
	cfg::variable<std::vector<std::string>> list{ "game/cli_list", strings{} };
	BOOST_TEST(cfg::load_config_file(file));
	cfg::set_variable("game/cli_list", "[a, [b]]");
	BOOST_TEST((*list == strings{ "a" }));

	dir.write("config.yaml", "game:\n  cli_list: [z]\n");
	BOOST_TEST(cfg::load_config_file(file));
	BOOST_TEST((*list == strings{ "z" }));
}

BOOST_AUTO_TEST_CASE(ABoolTakesOnlyTrueFalseOneOrZero_AnyOtherTextIsRefused)
{
	cfg::variable<bool> flag{ "game/flag", false };
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::project, "game/flag", "TRUE"));
	BOOST_TEST(*flag);
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/flag", "abc"));
	BOOST_TEST(*flag);
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::project, "game/flag", "0"));
	BOOST_TEST(!*flag);
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/flag", "False"));
	BOOST_TEST(!*flag);
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/flag", "1"));
	BOOST_TEST(*flag);
}

BOOST_AUTO_TEST_CASE(OnlyEngineVariablesCanBeOpenedToThePlayer_AndNeverAPathOrAList)
{
	BOOST_TEST(!cfg::allow_user_setting("project/trust", cfg::user_setting_kind::boolean));
	BOOST_TEST(!cfg::allow_user_setting("engine/", cfg::user_setting_kind::boolean));
	BOOST_TEST(!cfg::allow_user_setting("game/anything", cfg::user_setting_kind::boolean));

	cfg::variable<std::filesystem::path> folder{ "engine/test/folder", std::filesystem::path{} };
	cfg::variable<strings> tags{ "engine/test/tags", strings{} };
	BOOST_TEST(!cfg::allow_user_setting("engine/test/folder", cfg::user_setting_kind::text));
	BOOST_TEST(!cfg::allow_user_setting("engine/test/tags", cfg::user_setting_kind::text));

	cfg::variable<float> gain{ "engine/test/gain", 1.0f };
	BOOST_TEST(cfg::allow_user_setting("engine/test/gain", cfg::user_setting_kind::real));
	BOOST_TEST(*cfg::user_setting_kind_of("engine/test/gain") == cfg::user_setting_kind::real);
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "engine/test/gain", "0.25"));
	BOOST_TEST(*gain == 0.25f);
	BOOST_TEST(!cfg::set_layer_value(cfg::value_layer::user, "engine/test/folder", "elsewhere"));
}

BOOST_AUTO_TEST_CASE(TheOpeningIsSealedWhenAModuleLoads)
{
	BOOST_TEST(cfg::allow_user_setting("engine/test/before", cfg::user_setting_kind::integer));
	cfg::seal_user_settings();
	BOOST_TEST(!cfg::allow_user_setting("engine/test/after", cfg::user_setting_kind::integer));
	BOOST_TEST(!cfg::user_setting_kind_of("engine/test/after").has_value());
	BOOST_TEST(cfg::user_setting_kind_of("engine/test/before").has_value());
}

BOOST_AUTO_TEST_CASE(AValueOfAConfigFileOrTheCommandLine_IsNotLostWhenTheNameIsOpenedLater)
{
	cfg::variable<int> volume{ "engine/test/late_volume", 1 };
	BOOST_TEST(load("engine:\n  test:\n    late_volume: 30\n"));
	BOOST_TEST(*volume == 30);
	cfg::set_variable("engine/test/late_volume", "50");
	BOOST_TEST(*volume == 50);
	BOOST_TEST(cfg::allow_user_setting("engine/test/late_volume", cfg::user_setting_kind::integer));
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "engine/test/late_volume", "70"));
	BOOST_TEST(*volume == 50);
	BOOST_TEST(*cfg::layer_value(cfg::value_layer::project, "engine/test/late_volume") == "30");
	BOOST_TEST(*cfg::layer_value(cfg::value_layer::cli, "engine/test/late_volume") == "50");
}

BOOST_AUTO_TEST_CASE(ThePlayersChangesAreListedUntilTheyAreCleared)
{
	cfg::variable<int> v{ "game/changes", 1 };
	cfg::clear_user_layer_changes();
	cfg::set_layer_value(cfg::value_layer::user, "game/changes", "5");
	auto changes = cfg::user_layer_changes();
	BOOST_REQUIRE(changes.size() == 1u);
	BOOST_TEST(changes[0].first == "game/changes");
	BOOST_TEST(*changes[0].second == "5");
	cfg::clear_layer_value(cfg::value_layer::user, "game/changes");
	changes = cfg::user_layer_changes();
	BOOST_REQUIRE(changes.size() == 1u);
	BOOST_TEST(!changes[0].second.has_value());
	cfg::clear_user_layer_changes();
	BOOST_TEST(cfg::user_layer_changes().empty());
}

BOOST_AUTO_TEST_CASE(ThePlayersLayerDoesNotSetAPathOrAListVariableOfAGameName)
{
	cfg::variable<std::filesystem::path> folder{ "game/folder_for_player", std::filesystem::path{ "default" } };
	cfg::set_layer_value(cfg::value_layer::user, "game/folder_for_player", "/etc");
	BOOST_TEST(folder->generic_string() == "default");
}

BOOST_AUTO_TEST_SUITE_END()
