#include <boost/test/unit_test.hpp>
#include "edt_game_settings_view.h"
#include <snk/config/cfg_api.h>
#include <snk/config/cfg_variables.h>
#include <snk/game/gs_game_settings_registry.h>
#include <snk/game/gs_settings.h>
#include <limits>
#include <string>
#include <vector>

// The Game Settings panel without ImGui (#1544): the rows of the module's settings, the checks an edit goes through, the
// layer a value comes from, and what a change from outside does to the rows.

BOOST_TEST_DONT_PRINT_LOG_VALUE(gs::setting_source)
BOOST_TEST_DONT_PRINT_LOG_VALUE(gs::setting_kind)

namespace {

namespace view = edt::game_settings_view;

struct settings_fixture
{
	settings_fixture()
	{
		cfg::reset_layers_for_tests();
		const char* const quality_options[] = { "low", "medium", "high" };
		gs::setting_meta volume_meta;
		volume_meta.label = "Master volume";
		volume_meta.min = 0.0;
		volume_meta.max = 100.0;
		volume_meta.category = "audio";
		volume_meta.description = "How loud the game is";
		volume = settings.declare_int("audio/volume", 50, volume_meta);
		gs::setting_meta gain_meta;
		gain_meta.min = 0.0;
		gain_meta.max = 2.0;
		gain_meta.step = 0.1;
		gain_meta.category = "audio";
		gain = settings.declare_float("audio/gain", 1.0f, gain_meta);
		gs::setting_meta quality_meta;
		quality_meta.label = "Quality";
		quality_meta.options = quality_options;
		quality_meta.option_count = 3;
		quality_meta.category = "video";
		quality = settings.declare_text("video/quality", "medium", quality_meta);
		mute = settings.declare_bool("audio/mute", false, gs::setting_meta{ .category = "audio" });
		free_text = settings.declare_text("player_name", "anon");
		registry.add("game", settings);
	}
	~settings_fixture() { cfg::reset_layers_for_tests(); }

	const view::row& row_of(const view::model& model, std::uint32_t id) const
	{
		for (const view::row& entry : model.rows()) if (entry.id == id) return entry;
		BOOST_FAIL("no such row");
		return model.rows().front();
	}

	gs::game_settings settings;
	gs::game_settings_registry registry;
	gs::setting_int volume;
	gs::setting_float gain;
	gs::setting_text quality;
	gs::setting_bool mute;
	gs::setting_text free_text;
};

}

BOOST_FIXTURE_TEST_SUITE(EdtGameSettingsView, settings_fixture)

BOOST_AUTO_TEST_CASE(TheRowsHaveTheMetaAndTheValueOfEverySetting)
{
	const std::vector<view::row> rows = view::build_rows(settings);
	BOOST_REQUIRE(rows.size() == 5u);
	BOOST_TEST(rows[0].name == "game/audio/volume");
	BOOST_TEST(rows[0].label == "Master volume");
	BOOST_TEST(rows[0].description == "How loud the game is");
	BOOST_TEST(rows[0].category == "audio");
	BOOST_TEST(rows[0].kind == gs::setting_kind::integer);
	BOOST_TEST(rows[0].value == "50");
	BOOST_TEST(rows[0].has_range());
	BOOST_TEST(rows[0].source == gs::setting_source::default_value);
	BOOST_TEST(rows[1].label == "audio/gain");
	BOOST_TEST(rows[2].options == (std::vector<std::string>{ "low", "medium", "high" }), boost::test_tools::per_element());
	BOOST_TEST(rows[3].kind == gs::setting_kind::boolean);
	BOOST_TEST(rows[3].value == "false");
	BOOST_TEST(!rows[4].has_range());
}

BOOST_AUTO_TEST_CASE(TheSourceIsTheLayerTheValueComesFrom)
{
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::project, "game/audio/volume", "30"));
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/video/quality", "high"));
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::cli, "game/audio/mute", "true"));
	const std::vector<view::row> rows = view::build_rows(settings);
	BOOST_TEST(rows[0].source == gs::setting_source::project);
	BOOST_TEST(rows[0].value == "30");
	BOOST_TEST(rows[2].source == gs::setting_source::user);
	BOOST_TEST(rows[3].source == gs::setting_source::command_line);
	BOOST_TEST(rows[3].pinned_by_command_line);
	BOOST_TEST(view::source_text(rows[0].source) == "project");
	BOOST_TEST(view::source_text(rows[3].source) == "--set");
	BOOST_TEST(!rows[0].resettable());
	BOOST_TEST(rows[2].resettable());
}

BOOST_AUTO_TEST_CASE(RowsAreGroupedByCategoryInDeclarationOrder_AndFilteredByTheCaptionTheNameOrTheCategory)
{
	const std::vector<view::row> rows = view::build_rows(settings);
	const std::vector<view::group> all = view::make_groups(rows, "");
	BOOST_REQUIRE(all.size() == 3u);
	BOOST_TEST(all[0].category == "audio");
	BOOST_TEST(all[0].rows.size() == 3u);
	BOOST_TEST(all[1].category == "video");
	BOOST_TEST(all[2].category == "General");

	const std::vector<view::group> loud = view::make_groups(rows, "MASTER");
	BOOST_REQUIRE(loud.size() == 1u);
	BOOST_TEST(loud[0].rows.size() == 1u);
	BOOST_TEST(view::make_groups(rows, "video").size() == 1u);
	BOOST_TEST(view::make_groups(rows, "player_name").size() == 1u);
	BOOST_TEST(view::make_groups(rows, "nothing like it").empty());
}

BOOST_AUTO_TEST_CASE(ANumberOutsideTheRange_ANaN_AndATextOutsideTheOptions_AreNotTaken)
{
	const std::vector<view::row> rows = view::build_rows(settings);
	BOOST_TEST(view::set_int(settings, rows[0], 80).applied);
	BOOST_TEST(volume.get() == 80);

	const view::edit_result too_loud = view::set_int(settings, rows[0], 101);
	BOOST_TEST(!too_loud.applied);
	BOOST_TEST(!too_loud.message.empty());
	BOOST_TEST(volume.get() == 80);
	BOOST_TEST(!view::set_int(settings, rows[0], -1).applied);
	BOOST_TEST(!view::set_int(settings, rows[0], std::numeric_limits<long long>::max()).applied);

	BOOST_TEST(view::set_real(settings, rows[1], 1.5).applied);
	BOOST_TEST(gain.get() == 1.5f);
	BOOST_TEST(!view::set_real(settings, rows[1], 2.5).applied);
	BOOST_TEST(!view::set_real(settings, rows[1], std::numeric_limits<double>::quiet_NaN()).applied);
	BOOST_TEST(!view::set_real(settings, rows[1], std::numeric_limits<double>::infinity()).applied);
	BOOST_TEST(gain.get() == 1.5f);

	BOOST_TEST(view::set_text(settings, rows[2], "high").applied);
	BOOST_TEST(!view::set_text(settings, rows[2], "ultra").applied);
	BOOST_TEST(view::build_rows(settings)[2].value == "high");
	BOOST_TEST(view::set_text(settings, rows[4], "any text at all").applied);

	BOOST_TEST(view::set_bool(settings, rows[3], true).applied);
	BOOST_TEST(mute.get());
}

BOOST_AUTO_TEST_CASE(AnEditGoesToThePlayersLayer_AndResetTakesItAway)
{
	view::model model;
	BOOST_REQUIRE(model.refresh(&registry));
	const std::uint32_t id = volume.id;
	BOOST_TEST(model.set_int(id, 20).applied);
	BOOST_TEST(*cfg::layer_value(cfg::value_layer::user, "game/audio/volume") == "20");
	BOOST_TEST(model.refresh(&registry));
	BOOST_TEST(row_of(model, id).source == gs::setting_source::user);
	BOOST_TEST(row_of(model, id).value == "20");

	BOOST_TEST(model.reset(id).applied);
	BOOST_TEST(!cfg::layer_value(cfg::value_layer::user, "game/audio/volume").has_value());
	BOOST_TEST(model.refresh(&registry));
	BOOST_TEST(row_of(model, id).source == gs::setting_source::default_value);
	BOOST_TEST(row_of(model, id).value == "50");
}

BOOST_AUTO_TEST_CASE(WithoutAPlayersFile_TheValueStaysInMemoryAndTheMessageSaysSo)
{
	view::model model;
	BOOST_REQUIRE(model.refresh(&registry));
	const view::edit_result result = model.set_int(volume.id, 25);
	BOOST_TEST(result.applied);
	BOOST_TEST(!result.message.empty());
	BOOST_TEST(volume.get() == 25);
}

BOOST_AUTO_TEST_CASE(AValueHeldByTheCommandLine_IsStoredButSaysItDoesNotShow)
{
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::cli, "game/audio/volume", "10"));
	view::model model;
	BOOST_REQUIRE(model.refresh(&registry));
	const view::edit_result result = model.set_int(volume.id, 70);
	BOOST_TEST(result.applied);
	BOOST_TEST(result.message.find("--set") != std::string::npos);
	BOOST_TEST(volume.get() == 10);
	BOOST_TEST(*cfg::layer_value(cfg::value_layer::user, "game/audio/volume") == "70");
}

BOOST_AUTO_TEST_CASE(AChangeFromOutside_ShowsInTheRowsAtTheNextRefresh_AndAQuietFrameRebuildsNothing)
{
	view::model model;
	BOOST_TEST(model.refresh(&registry));
	BOOST_TEST(!model.refresh(&registry));
	BOOST_TEST(model.module() == "game");
	BOOST_TEST(row_of(model, volume.id).value == "50");

	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/audio/volume", "65"));
	BOOST_TEST(model.refresh(&registry));
	BOOST_TEST(row_of(model, volume.id).value == "65");
	BOOST_TEST(row_of(model, volume.id).source == gs::setting_source::user);
	BOOST_TEST(!model.refresh(&registry));

	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::cli, "game/audio/volume", "5"));
	BOOST_TEST(model.refresh(&registry));
	BOOST_TEST(row_of(model, volume.id).source == gs::setting_source::command_line);
}

BOOST_AUTO_TEST_CASE(WhenTheModuleGoesOrComesBack_TheRowsGoAndComeBack_WithoutKeepingThePointer)
{
	view::model model;
	BOOST_REQUIRE(model.refresh(&registry));
	BOOST_TEST(!model.empty());

	registry.remove(settings);
	BOOST_TEST(model.refresh(&registry));
	BOOST_TEST(model.empty());
	BOOST_TEST(model.module().empty());
	BOOST_TEST(!model.set_int(volume.id, 1).applied);
	BOOST_TEST(!model.refresh(&registry));

	gs::game_settings reloaded;
	const gs::setting_int again = reloaded.declare_int("audio/volume", 7);
	registry.add("game", reloaded);
	BOOST_TEST(model.refresh(&registry));
	BOOST_REQUIRE(model.rows().size() == 1u);
	BOOST_TEST(model.rows()[0].value == "7");
	BOOST_TEST(model.set_int(again.id, 9).applied);
	registry.remove(reloaded);
	BOOST_TEST(model.refresh(nullptr));
}

BOOST_AUTO_TEST_CASE(ResetAllTakesEveryPlayersValueAway)
{
	view::model model;
	BOOST_REQUIRE(model.refresh(&registry));
	BOOST_TEST(model.set_int(volume.id, 1).applied);
	BOOST_TEST(model.set_text(quality.id, "low").applied);
	BOOST_TEST(model.refresh(&registry));
	BOOST_TEST(model.reset_all().applied);
	BOOST_TEST(model.refresh(&registry));
	BOOST_TEST(row_of(model, volume.id).value == "50");
	BOOST_TEST(row_of(model, quality.id).value == "medium");
}

BOOST_AUTO_TEST_SUITE_END()
