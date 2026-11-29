#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include <snk/config/cfg_api.h>
#include <snk/config/cfg_variables.h>
#include <snk/ecs/ecs_bus.hpp>
#include <snk/ecs/ecs_bus_context.hpp>
#include <snk/ecs/ecs_system.h>
#include <snk/game/gs_setting_delivery.h>
#include <snk/game/gs_settings.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/scn_event_subscriptions.h>
#include <snk/scene/scn_scene_layer.h>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

// The change signal of the game settings (#1170): generation() for polling, one gs::setting_changed per setting and frame
// to every world of the module's layer, describe() for the editor.

BOOST_TEST_DONT_PRINT_LOG_VALUE(gs::setting_source)
BOOST_TEST_DONT_PRINT_LOG_VALUE(gs::setting_kind)

namespace {

constexpr auto one_frame = std::chrono::duration<float>(0.001f);

struct changes_fixture : test_util::scene_env
{
	changes_fixture()
		: mgr(*rs, *assembler, sf)
	{
		cfg::reset_layers_for_tests();
		mgr.add_event<gs::setting_changed>();
		layer = &mgr.create_layer();
		world("play", "w", layer);
		subscription = layer->subscriptions().subscribe<gs::setting_changed>({}, [this](ecs::bus_context& ctx, const ecs::envelope<gs::setting_changed>& e) {
			heard.push_back(std::string{ ctx.set() } + "/" + std::string{ ctx.world() } + ":" + e.payload.name);
		});
	}

	~changes_fixture()
	{
		delivery.unbind(settings);
		cfg::reset_layers_for_tests();
	}

	scn::world_context& world(std::string_view set_name, std::string_view name, scn::scene_layer* owner)
	{
		auto& set = mgr.find_set(set_name) ? *mgr.find_set(set_name) : mgr.create_set(set_name, owner);
		return set.create_context(name, static_cast<uint32_t>(set.size()));
	}

	void bind() { delivery.bind(settings, *layer, mgr); }

	std::vector<std::string> frame()
	{
		heard.clear();
		delivery.deliver(mgr);
		mgr.update(one_frame);
		return heard;
	}

	static std::vector<std::string> names(std::initializer_list<const char*> list)
	{
		return { list.begin(), list.end() };
	}

	ecs::system_factory sf;
	scn::context_manager mgr;
	scn::scene_layer* layer = nullptr;
	gs::game_settings settings;
	gs::setting_delivery delivery;
	std::vector<std::string> heard;
	ecs::connection subscription;
};

}

BOOST_FIXTURE_TEST_SUITE(GsSettingChangesTests, changes_fixture)

BOOST_AUTO_TEST_CASE(ManyChangesOfOneSetting_AreOneEvent_AndGenerationCountsEachChange)
{
	bind();
	const gs::setting_int volume = settings.declare_int("volume", 10);
	BOOST_TEST(settings.generation() == 0u);
	BOOST_TEST(settings.set(volume, 20));
	BOOST_TEST(settings.set(volume, 30));
	BOOST_TEST(settings.set(volume, 40));
	BOOST_TEST(settings.generation() == 3u);
	BOOST_TEST((frame() == names({ "play/w:volume" })));
	BOOST_TEST(frame().empty());
}

BOOST_AUTO_TEST_CASE(AValueEqualToTheCurrentOne_IsNoEventAndNoGeneration)
{
	bind();
	const gs::setting_int volume = settings.declare_int("volume", 10);
	BOOST_TEST(settings.set(volume, 20));
	frame();
	const std::uint64_t before = settings.generation();
	BOOST_TEST(settings.set(volume, 20));
	BOOST_TEST(settings.generation() == before);
	BOOST_TEST(frame().empty());
}

BOOST_AUTO_TEST_CASE(TheStartingValueOfADeclaration_IsNotAChange)
{
	bind();
	cfg::set_variable("game/volume", "55");
	const gs::setting_int volume = settings.declare_int("volume", 10);
	BOOST_TEST(volume.get() == 55);
	BOOST_TEST(settings.generation() == 0u);
	BOOST_TEST(frame().empty());
}

BOOST_AUTO_TEST_CASE(PuttingTheValueBackToTheDefault_IsAChange)
{
	bind();
	const gs::setting_int volume = settings.declare_int("volume", 10);
	BOOST_TEST(settings.set(volume, 20));
	frame();
	BOOST_TEST(settings.set(volume, 10));
	BOOST_TEST(volume.get() == 10);
	BOOST_TEST((frame() == names({ "play/w:volume" })));
}

BOOST_AUTO_TEST_CASE(AResetThatChangesTheValue_IsAChange)
{
	bind();
	const gs::setting_int volume = settings.declare_int("volume", 10);
	BOOST_TEST(settings.set(volume, 20));
	frame();
	BOOST_TEST(settings.reset(volume.id));
	BOOST_TEST(volume.get() == 10);
	BOOST_TEST(settings.generation() == 2u);
	BOOST_TEST((frame() == names({ "play/w:volume" })));
}

BOOST_AUTO_TEST_CASE(ABooleanToggledOnAndOff_IsAnnouncedBothTimes)
{
	bind();
	const gs::setting_bool mute = settings.declare_bool("mute", false);
	BOOST_TEST(settings.set(mute, true));
	BOOST_TEST((frame() == names({ "play/w:mute" })));
	BOOST_TEST(settings.set(mute, false));
	BOOST_TEST((frame() == names({ "play/w:mute" })));
	BOOST_TEST(settings.generation() == 2u);
}

BOOST_AUTO_TEST_CASE(ABooleanWhoseDefaultIsTrue_IsAnnouncedWhenItGoesToFalseAndBack)
{
	bind();
	const gs::setting_bool subtitles = settings.declare_bool("subtitles", true);
	BOOST_TEST(settings.set(subtitles, false));
	BOOST_TEST(!subtitles.get());
	BOOST_TEST((frame() == names({ "play/w:subtitles" })));
	BOOST_TEST(settings.set(subtitles, true));
	BOOST_TEST((frame() == names({ "play/w:subtitles" })));
}

BOOST_AUTO_TEST_CASE(WithAProjectLayerUnderneath_OneSetIsOneChange)
{
	bind();
	cfg::load_config_text("game:\n  volume: 40\n", std::filesystem::path{});
	const gs::setting_int volume = settings.declare_int("volume", 10);
	BOOST_TEST(volume.get() == 40);
	BOOST_TEST(settings.generation() == 0u);
	BOOST_TEST(settings.set(volume, 55));
	BOOST_TEST(settings.generation() == 1u);
	BOOST_TEST((frame() == names({ "play/w:volume" })));
	BOOST_TEST(settings.set(volume, 40));
	BOOST_TEST(settings.generation() == 2u);
}

BOOST_AUTO_TEST_CASE(TheSameNumberWrittenInAnotherWay_IsNoChange)
{
	bind();
	const gs::setting_float gain = settings.declare_float("gain", 0.5f);
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/gain", "0.50"));
	BOOST_TEST(settings.generation() == 0u);
	BOOST_TEST(frame().empty());
	BOOST_TEST(gain.get() == 0.5f);
}

BOOST_AUTO_TEST_CASE(AProjectFileReadAgain_AnnouncesWhatItChanged)
{
	bind();
	cfg::load_config_text("game:\n  volume: 40\n", std::filesystem::path{});
	const gs::setting_int volume = settings.declare_int("volume", 10);
	cfg::load_config_text("game:\n  volume: 60\n", std::filesystem::path{});
	BOOST_TEST(volume.get() == 60);
	BOOST_TEST((frame() == names({ "play/w:volume" })));
	cfg::load_config_text("game:\n  volume: 60\n", std::filesystem::path{});
	BOOST_TEST(frame().empty());
}

BOOST_AUTO_TEST_CASE(ARefusedPlayerText_OverAProjectReload_StillGivesOneEvent)
{
	bind();
	const char* const options[] = { "low", "high" };
	gs::setting_meta meta;
	meta.options = options;
	meta.option_count = 2;
	const gs::setting_text quality = settings.declare_text("quality", "low", meta);
	cfg::set_layer_value(cfg::value_layer::user, "game/quality", "ultra");
	char value[16] = {};
	settings.copy_text(quality, value, sizeof(value));
	BOOST_TEST(std::string{ value } == "low");
	BOOST_TEST(settings.generation() == 0u);
	BOOST_TEST(frame().empty());

	BOOST_TEST(cfg::load_config_text("game:\n  quality: high\n", std::filesystem::path{}));
	settings.copy_text(quality, value, sizeof(value));
	BOOST_TEST(std::string{ value } == "high");
	BOOST_TEST(settings.generation() == 1u);
	BOOST_TEST((frame() == names({ "play/w:quality" })));

	BOOST_TEST(cfg::load_config_text("game:\n  quality: high\n", std::filesystem::path{}));
	BOOST_TEST(frame().empty());
}

BOOST_AUTO_TEST_CASE(ASettingTheCommandLineHolds_IsNeverAnnounced)
{
	bind();
	cfg::set_variable("game/volume", "70");
	const gs::setting_int volume = settings.declare_int("volume", 10);
	BOOST_TEST(settings.set(volume, 20));
	BOOST_TEST(volume.get() == 70);
	BOOST_TEST(settings.generation() == 0u);
	BOOST_TEST(frame().empty());
}

BOOST_AUTO_TEST_CASE(DescribeShowsTheLayerTheValueCameFrom_AndItsMeta)
{
	const char* const options[] = { "low", "high" };
	gs::setting_meta meta;
	meta.label = "Quality";
	meta.category = "video";
	meta.options = options;
	meta.option_count = 2;
	const gs::setting_text quality = settings.declare_text("video/quality", "low", meta);
	gs::setting_info info;
	BOOST_TEST_REQUIRE(settings.describe(quality.id, info));
	BOOST_TEST(info.kind == gs::setting_kind::text);
	BOOST_TEST(info.source == gs::setting_source::default_value);
	BOOST_TEST(std::string{ info.name } == "video/quality");
	BOOST_TEST(std::string{ info.label } == "Quality");
	BOOST_TEST(std::string{ info.category } == "video");
	BOOST_TEST(info.option_count == 2u);
	BOOST_TEST(std::string{ settings.option(quality.id, 1) } == "high");
	BOOST_TEST(settings.option(quality.id, 2) == nullptr);

	BOOST_TEST(settings.set(quality, "high"));
	BOOST_TEST_REQUIRE(settings.describe(quality.id, info));
	BOOST_TEST(info.source == gs::setting_source::user);
	char value[16] = {};
	BOOST_TEST(settings.copy_value(quality.id, value, sizeof(value)) == 4u);
	BOOST_TEST(std::string{ value } == "high");

	cfg::set_variable("game/video/quality", "low");
	BOOST_TEST_REQUIRE(settings.describe(quality.id, info));
	BOOST_TEST(info.source == gs::setting_source::command_line);
}

BOOST_AUTO_TEST_CASE(TheSourceIsUserForAValueTheFileGave_AndNotForOneThatWasRefused)
{
	const char* const options[] = { "low", "high" };
	gs::setting_meta meta;
	meta.options = options;
	meta.option_count = 2;
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/video/quality", "high"));
	BOOST_TEST(cfg::set_layer_value(cfg::value_layer::user, "game/video/shadows", "ultra"));
	const gs::setting_text quality = settings.declare_text("video/quality", "low", meta);
	const gs::setting_text shadows = settings.declare_text("video/shadows", "low", meta);
	gs::setting_info info;
	BOOST_TEST_REQUIRE(settings.describe(quality.id, info));
	BOOST_TEST(info.source == gs::setting_source::user);
	BOOST_TEST_REQUIRE(settings.describe(shadows.id, info));
	BOOST_TEST(info.source == gs::setting_source::default_value);
}

BOOST_AUTO_TEST_CASE(CopyValueWritesNumbersAndBooleansAsText)
{
	const gs::setting_bool mute = settings.declare_bool("mute", false);
	const gs::setting_float gain = settings.declare_float("gain", 0.5f);
	BOOST_TEST(settings.set(mute, true));
	char buffer[16] = {};
	BOOST_TEST(settings.copy_value(mute.id, buffer, sizeof(buffer)) == 4u);
	BOOST_TEST(std::string{ buffer } == "true");
	BOOST_TEST(settings.copy_value(gain.id, nullptr, 0) == 3u);
	BOOST_TEST(settings.copy_value(999, buffer, sizeof(buffer)) == 0u);
}

BOOST_AUTO_TEST_CASE(ANameLongerThanTheEventCanCarry_IsRefused)
{
	BOOST_TEST(settings.declare_int(std::string(80, 'a'), 1).valid());
	BOOST_TEST(!settings.declare_int(std::string(81, 'a'), 1).valid());
}

BOOST_AUTO_TEST_CASE(TheEventGoesOncePerFrame_ToEveryWorldOfTheLayer_AndToNoOtherLayer)
{
	bind();
	world("play", "b", layer);
	scn::scene_layer& other = mgr.create_layer();
	world("other", "c", &other);

	const gs::setting_int volume = settings.declare_int("volume", 10);
	const gs::setting_bool mute = settings.declare_bool("mute", false);
	settings.set(volume, 20);
	settings.set(volume, 30);
	settings.set(mute, true);
	std::vector<std::string> got = frame();
	std::ranges::sort(got);
	BOOST_TEST((got == names({ "play/b:mute", "play/b:volume", "play/w:mute", "play/w:volume" })));
	BOOST_TEST(frame().empty());
}

BOOST_AUTO_TEST_CASE(AWorldMadeAfterTheChange_DoesNotHearIt_ButGenerationTellsIt)
{
	bind();
	const gs::setting_int volume = settings.declare_int("volume", 10);
	settings.set(volume, 20);
	heard.clear();
	delivery.deliver(mgr);
	world("play", "late", layer);
	mgr.update(one_frame);
	BOOST_TEST((heard == names({ "play/w:volume" })));
	BOOST_TEST(settings.generation() == 1u);
}

BOOST_AUTO_TEST_CASE(AnotherContextManager_DoesNotTakeTheChanges)
{
	bind();
	const gs::setting_int volume = settings.declare_int("volume", 10);
	settings.set(volume, 20);
	scn::context_manager stranger(*rs, *assembler, sf);
	stranger.add_event<gs::setting_changed>();
	delivery.deliver(stranger);
	BOOST_TEST((frame() == names({ "play/w:volume" })));
}

BOOST_AUTO_TEST_SUITE_END()
