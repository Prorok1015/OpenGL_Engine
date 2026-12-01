#include <boost/test/unit_test.hpp>
#include "edt_game_settings_view.h"
#include "test_temp_dir.hpp"
#include <snk/config/cfg_api.h>
#include <snk/config/cfg_variables.h>
#include <snk/game/gs_game_settings_registry.h>
#include <snk/game/gs_settings.h>
#include <snk/game/gs_user_settings_file.h>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <string>
#include <vector>

// The Game Settings panel without ImGui (#1544): the rows of the modules' settings, the checks an edit goes through, the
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
		declare(settings);
		registry.add("game", settings);
	}
	~settings_fixture() { cfg::reset_layers_for_tests(); }

	// `prefix` keeps the variables of a second set of settings apart: a name is one variable of the configuration.
	void declare(gs::game_settings& target, const std::string& prefix = {})
	{
		const char* const quality_options[] = { "low", "medium", "high" };
		gs::setting_meta volume_meta;
		volume_meta.label = "Master volume";
		volume_meta.min = 0.0;
		volume_meta.max = 100.0;
		volume_meta.category = "audio";
		volume_meta.description = "How loud the game is";
		volume = target.declare_int(prefix + "audio/volume", 50, volume_meta);
		gs::setting_meta gain_meta;
		gain_meta.min = 0.0;
		gain_meta.max = 2.0;
		gain_meta.step = 0.1;
		gain_meta.category = "audio";
		gain = target.declare_float(prefix + "audio/gain", 1.0f, gain_meta);
		gs::setting_meta quality_meta;
		quality_meta.label = "Quality";
		quality_meta.options = quality_options;
		quality_meta.option_count = 3;
		quality_meta.category = "video";
		quality = target.declare_text(prefix + "video/quality", "medium", quality_meta);
		gs::setting_meta mute_meta;
		mute_meta.category = "audio";
		mute = target.declare_bool(prefix + "audio/mute", false, mute_meta);
		free_text = target.declare_text(prefix + "player_name", "anon");
	}

	static const view::row& row_of(const view::section& part, std::uint32_t id)
	{
		for (const view::row& entry : part.rows) if (entry.id == id) return entry;
		BOOST_FAIL("no such row");
		return part.rows.front();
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

	BOOST_REQUIRE(view::make_groups(rows, "MASTER").size() == 1u);
	BOOST_TEST(view::make_groups(rows, "MASTER")[0].rows.size() == 1u);
	BOOST_TEST(view::make_groups(rows, "video").size() == 1u);
	BOOST_TEST(view::make_groups(rows, "player_name").size() == 1u);
	BOOST_TEST(view::make_groups(rows, "nothing like it").empty());
}

BOOST_AUTO_TEST_CASE(ANumberOutsideTheRange_ANaN_AndATextOutsideTheOptions_AreNotTaken)
{
	const std::vector<view::row> rows = view::build_rows(settings);
	BOOST_TEST(view::set_int(settings, rows[0], 80, false).applied);
	BOOST_TEST(volume.get() == 80);

	const view::edit_result too_loud = view::set_int(settings, rows[0], 101, false);
	BOOST_TEST(!too_loud.applied);
	BOOST_TEST(!too_loud.message.empty());
	BOOST_TEST(volume.get() == 80);
	BOOST_TEST(!view::set_int(settings, rows[0], -1, false).applied);
	BOOST_TEST(!view::set_int(settings, rows[0], std::numeric_limits<long long>::max(), false).applied);

	BOOST_TEST(view::set_real(settings, rows[1], 1.5, false).applied);
	BOOST_TEST(gain.get() == 1.5f);
	BOOST_TEST(!view::set_real(settings, rows[1], 2.5, false).applied);
	BOOST_TEST(!view::set_real(settings, rows[1], std::numeric_limits<double>::quiet_NaN(), false).applied);
	BOOST_TEST(!view::set_real(settings, rows[1], std::numeric_limits<double>::infinity(), false).applied);
	BOOST_TEST(gain.get() == 1.5f);

	BOOST_TEST(view::set_text(settings, rows[2], "high", false).applied);
	BOOST_TEST(!view::set_text(settings, rows[2], "ultra", false).applied);
	BOOST_TEST(view::build_rows(settings)[2].value == "high");
	BOOST_TEST(view::set_text(settings, rows[4], "any text at all", false).applied);
	const std::string too_long(gs::k_max_user_setting_text_bytes + 1, 'x');
	BOOST_TEST(!view::set_text(settings, rows[4], too_long, false).applied);
	BOOST_TEST(view::build_rows(settings)[4].value == "any text at all");

	BOOST_TEST(view::set_bool(settings, rows[3], true, false).applied);
	BOOST_TEST(mute.get());
}

BOOST_AUTO_TEST_CASE(AnEditGoesToThePlayersLayer_AndResetTakesItAway)
{
	view::model model;
	BOOST_REQUIRE(model.refresh(&registry, false));
	BOOST_TEST(model.set_int("game", volume.id, 20).applied);
	BOOST_TEST(*cfg::layer_value(cfg::value_layer::user, "game/audio/volume") == "20");
	BOOST_TEST(model.refresh(&registry, false));
	BOOST_TEST(row_of(model.sections()[0], volume.id).source == gs::setting_source::user);
	BOOST_TEST(row_of(model.sections()[0], volume.id).value == "20");

	BOOST_TEST(model.reset("game", volume.id).applied);
	BOOST_TEST(!cfg::layer_value(cfg::value_layer::user, "game/audio/volume").has_value());
	BOOST_TEST(model.refresh(&registry, false));
	BOOST_TEST(row_of(model.sections()[0], volume.id).source == gs::setting_source::default_value);
	BOOST_TEST(row_of(model.sections()[0], volume.id).value == "50");
}

BOOST_AUTO_TEST_CASE(WithoutAPlayersFile_NothingIsSavedAndNothingIsSaidPerEdit)
{
	view::model model;
	BOOST_REQUIRE(model.refresh(&registry, false));
	BOOST_TEST(!model.user_file());
	const view::edit_result result = model.set_int("game", volume.id, 25);
	BOOST_TEST(result.applied);
	BOOST_TEST(result.message.empty());
	BOOST_TEST(volume.get() == 25);
}

BOOST_AUTO_TEST_CASE(WithAPlayersFile_AnEditIsWrittenAndSilent_AFailedWriteIsSaid)
{
	test_util::temp_dir dir{ "edt_game_settings_view" };
	const std::filesystem::path file = dir.path() / "settings" / "user_settings.json";
	gs::user_settings service;
	service.set_file(file);
	gs::game_settings with_file(&service);
	declare(with_file, "w_");
	registry.add("game", with_file);

	view::model model;
	BOOST_REQUIRE(model.refresh(&registry, true));
	const view::edit_result written = model.set_int("game", volume.id, 33);
	BOOST_TEST(written.applied);
	BOOST_TEST(written.message.empty());
	BOOST_TEST(std::filesystem::exists(file));

	const std::filesystem::path blocked = dir.path() / "blocked";
	{ std::ofstream{ blocked } << "a file where a folder should be"; }
	gs::user_settings broken;
	broken.set_file(blocked / "user_settings.json");
	gs::game_settings without_room(&broken);
	declare(without_room, "v_");
	registry.add("game", without_room);
	BOOST_REQUIRE(model.refresh(&registry, true));
	const view::edit_result failed = model.set_int("game", volume.id, 34);
	BOOST_TEST(failed.applied);
	BOOST_TEST(!failed.message.empty());
	BOOST_TEST(volume.get() == 34);
	registry.remove(without_room);
	registry.remove(with_file);
}

BOOST_AUTO_TEST_CASE(AValueHeldByTheCommandLine_CannotBeEdited_ButCanBeResetWithItsOwnWords)
{
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::cli, "game/audio/volume", "10"));
	view::model model;
	BOOST_REQUIRE(model.refresh(&registry, false));
	const view::edit_result refused = model.set_int("game", volume.id, 70);
	BOOST_TEST(!refused.applied);
	BOOST_TEST(refused.message.find("--set") != std::string::npos);
	BOOST_TEST(!cfg::layer_value(cfg::value_layer::user, "game/audio/volume").has_value());
	BOOST_TEST(volume.get() == 10);
	BOOST_TEST(model.set_real("game", gain.id, 1.0).applied);

	// The player's value is under --set's: nothing shows, so nothing is rebuilt.
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/audio/volume", "70"));
	model.refresh(&registry, false);
	const view::edit_result reset = model.reset("game", volume.id);
	BOOST_TEST(reset.applied);
	BOOST_TEST(reset.message.find("--set still decides") != std::string::npos);
	BOOST_TEST(!cfg::layer_value(cfg::value_layer::user, "game/audio/volume").has_value());
	BOOST_TEST(volume.get() == 10);
}

BOOST_AUTO_TEST_CASE(AChangeFromOutside_ShowsInTheRowsAtTheNextRefresh_AndAQuietFrameRebuildsNothing)
{
	view::model model;
	BOOST_TEST(model.refresh(&registry, false));
	BOOST_TEST(!model.refresh(&registry, false));
	BOOST_REQUIRE(model.sections().size() == 1u);
	BOOST_TEST(model.sections()[0].module == "game");
	BOOST_TEST(row_of(model.sections()[0], volume.id).value == "50");

	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/audio/volume", "65"));
	BOOST_TEST(model.refresh(&registry, false));
	BOOST_TEST(row_of(model.sections()[0], volume.id).value == "65");
	BOOST_TEST(row_of(model.sections()[0], volume.id).source == gs::setting_source::user);
	BOOST_TEST(!model.refresh(&registry, false));

	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::cli, "game/audio/volume", "5"));
	BOOST_TEST(model.refresh(&registry, false));
	BOOST_TEST(row_of(model.sections()[0], volume.id).source == gs::setting_source::command_line);
}

BOOST_AUTO_TEST_CASE(TwoEditsInOneFrame_BothApply_AForeignChangeBetweenThemRefusesTheSecond_TheRowsShowBothAfterRefresh)
{
	view::model model;
	BOOST_REQUIRE(model.refresh(&registry, false));
	BOOST_TEST(model.set_int("game", volume.id, 70).applied);
	BOOST_TEST(model.set_bool("game", mute.id, true).applied);
	BOOST_TEST(model.refresh(&registry, false));
	BOOST_TEST(row_of(model.sections()[0], volume.id).value == "70");
	BOOST_TEST(row_of(model.sections()[0], mute.id).value == "true");

	BOOST_TEST(model.set_int("game", volume.id, 80).applied);
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/audio/gain", "1.5"));
	const view::edit_result refused = model.set_bool("game", mute.id, false);
	BOOST_TEST(!refused.applied);
	BOOST_TEST(!refused.message.empty());
	BOOST_TEST(model.refresh(&registry, false));
	BOOST_TEST(row_of(model.sections()[0], volume.id).value == "80");
	BOOST_TEST(model.set_bool("game", mute.id, false).applied);
}

BOOST_AUTO_TEST_CASE(TheFilterRebuildsTheGroupsOnlyWhenItChanges)
{
	view::model model;
	BOOST_REQUIRE(model.refresh(&registry, false));
	BOOST_TEST(model.sections()[0].groups.size() == 3u);
	model.set_filter("video");
	BOOST_TEST(model.sections()[0].groups.size() == 1u);
	model.set_filter("video");
	BOOST_TEST(model.sections()[0].groups.size() == 1u);
	model.set_filter("");
	BOOST_TEST(model.sections()[0].groups.size() == 3u);
	model.set_filter("video");
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/audio/volume", "65"));
	BOOST_TEST(model.refresh(&registry, false));
	BOOST_TEST(model.sections()[0].groups.size() == 1u);
}

BOOST_AUTO_TEST_CASE(WhenTheModuleGoesOrComesBack_TheRowsGoAndComeBack_WithoutKeepingThePointer)
{
	view::model model;
	BOOST_REQUIRE(model.refresh(&registry, false));
	BOOST_TEST(!model.empty());

	registry.remove(settings);
	BOOST_TEST(model.refresh(&registry, false));
	BOOST_TEST(model.empty());
	BOOST_TEST(model.sections().empty());
	BOOST_TEST(!model.set_int("game", volume.id, 1).applied);
	BOOST_TEST(!model.refresh(&registry, false));

	gs::game_settings reloaded;
	const gs::setting_int again = reloaded.declare_int("other_volume", 7);
	registry.add("game", reloaded);
	BOOST_TEST(model.refresh(&registry, false));
	BOOST_REQUIRE(model.sections().size() == 1u);
	BOOST_REQUIRE(model.sections()[0].rows.size() == 1u);
	BOOST_TEST(model.sections()[0].rows[0].value == "7");
	BOOST_TEST(model.set_int("game", again.id, 9).applied);
	registry.remove(reloaded);
	BOOST_TEST(model.refresh(nullptr, false));
}

BOOST_AUTO_TEST_CASE(AnIdOfTheOldSettings_IsNotAppliedToTheNewOnes)
{
	view::model model;
	BOOST_REQUIRE(model.refresh(&registry, false));
	BOOST_TEST(model.has_row("game", mute.id));

	gs::game_settings reloaded;
	reloaded.declare_int("fresh_volume", 7);
	registry.add("game", reloaded);
	BOOST_TEST(!model.set_bool("game", mute.id, true).applied);
	BOOST_TEST(model.refresh(&registry, false));
	BOOST_TEST(!model.has_row("game", mute.id));
	BOOST_TEST(!model.set_bool("game", mute.id, true).applied);
	registry.remove(reloaded);
}

BOOST_AUTO_TEST_CASE(NewSettingsAtTheSameAddress_AreRead_NotTheOldRows)
{
	view::model model;
	BOOST_REQUIRE(model.refresh(&registry, false));
	auto first = std::make_unique<gs::game_settings>();
	first->declare_int("a", 1);
	registry.add("other", *first);
	BOOST_TEST(model.refresh(&registry, false));
	BOOST_REQUIRE(model.sections().size() == 2u);
	BOOST_TEST(model.sections()[1].rows[0].name == "game/a");

	registry.remove(*first);
	const void* address = first.get();
	first.reset();
	auto second = std::make_unique<gs::game_settings>();
	second->declare_text("b", "x");
	if (static_cast<const void*>(second.get()) != address) BOOST_TEST_MESSAGE("the allocator gave another address; the revision check is still what is tested");
	registry.add("other", *second);
	BOOST_TEST(model.refresh(&registry, false));
	BOOST_REQUIRE(model.sections().size() == 2u);
	BOOST_TEST(model.sections()[1].rows[0].name == "game/b");
	registry.remove(*second);
}

BOOST_AUTO_TEST_CASE(SeveralModulesAreShownEachWithItsOwnSettings)
{
	gs::game_settings other;
	const gs::setting_int jumps = other.declare_int("jumps", 2);
	registry.add("extra", other);
	view::model model;
	BOOST_REQUIRE(model.refresh(&registry, false));
	BOOST_REQUIRE(model.sections().size() == 2u);
	BOOST_TEST(model.sections()[0].module == "game");
	BOOST_TEST(model.sections()[1].module == "extra");
	BOOST_TEST(model.set_int("extra", jumps.id, 5).applied);
	BOOST_TEST(jumps.get() == 5);
	BOOST_TEST(volume.get() == 50);
	registry.remove(other);
}

BOOST_AUTO_TEST_CASE(ResetAllTakesEveryPlayersValueAway_AlsoPastASettingTheCommandLineHolds)
{
	view::model model;
	BOOST_REQUIRE(model.refresh(&registry, false));
	BOOST_TEST(model.set_int("game", volume.id, 1).applied);
	// The settings moved: the rows are read again before the next edit, as the panel does every frame.
	BOOST_TEST(!model.set_text("game", quality.id, "low").applied);
	BOOST_TEST(model.refresh(&registry, false));
	BOOST_TEST(model.set_text("game", quality.id, "low").applied);
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::cli, "game/audio/mute", "true"));
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/audio/mute", "false"));
	BOOST_TEST(model.refresh(&registry, false));
	BOOST_TEST(model.reset_all().applied);
	BOOST_TEST(model.refresh(&registry, false));
	BOOST_TEST(row_of(model.sections()[0], volume.id).value == "50");
	BOOST_TEST(row_of(model.sections()[0], quality.id).value == "medium");
	BOOST_TEST(!cfg::layer_value(cfg::value_layer::user, "game/audio/mute").has_value());
}

BOOST_AUTO_TEST_SUITE_END()
