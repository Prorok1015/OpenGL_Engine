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
	}

	~changes_fixture()
	{
		gs::unbind_settings(settings);
		cfg::reset_layers_for_tests();
	}

	scn::world_context& world(std::string_view set_name, std::string_view name, scn::scene_layer* owner)
	{
		auto& set = mgr.find_set(set_name) ? *mgr.find_set(set_name) : mgr.create_set(set_name, owner);
		return set.create_context(name, static_cast<uint32_t>(set.size()));
	}

	std::vector<std::string> take_all()
	{
		std::vector<gs::setting_changed> out(gs::game_settings::k_max_settings);
		const std::size_t count = settings.take_changes(out.data(), out.size());
		std::vector<std::string> names;
		for (std::size_t i = 0; i < count; ++i) names.emplace_back(out[i].name);
		return names;
	}

	ecs::system_factory sf;
	scn::context_manager mgr;
	scn::scene_layer* layer = nullptr;
	gs::game_settings settings;
};

}

BOOST_FIXTURE_TEST_SUITE(GsSettingChangesTests, changes_fixture)

BOOST_AUTO_TEST_CASE(ManyChangesOfOneSetting_AreOneEntry_AndGenerationCountsEachChange)
{
	const gs::setting_int volume = settings.declare_int("volume", 10);
	BOOST_TEST(settings.generation() == 0u);
	BOOST_TEST(settings.set(volume, 20));
	BOOST_TEST(settings.set(volume, 30));
	BOOST_TEST(settings.set(volume, 40));
	BOOST_TEST(settings.generation() == 3u);
	const std::vector<std::string> names = take_all();
	BOOST_TEST_REQUIRE(names.size() == 1u);
	BOOST_TEST(names[0] == "volume");
	BOOST_TEST(take_all().empty());
}

BOOST_AUTO_TEST_CASE(AValueEqualToTheCurrentOne_AddsNoEntryAndNoGeneration)
{
	const gs::setting_int volume = settings.declare_int("volume", 10);
	BOOST_TEST(settings.set(volume, 20));
	take_all();
	const std::uint64_t before = settings.generation();
	BOOST_TEST(settings.set(volume, 20));
	BOOST_TEST(settings.generation() == before);
	BOOST_TEST(take_all().empty());
}

BOOST_AUTO_TEST_CASE(TheStartingValueOfADeclaration_IsNotAChange)
{
	cfg::set_variable("game/volume", "55");
	const gs::setting_int volume = settings.declare_int("volume", 10);
	BOOST_TEST(volume.get() == 55);
	BOOST_TEST(settings.generation() == 0u);
	BOOST_TEST(take_all().empty());
}

BOOST_AUTO_TEST_CASE(AResetThatChangesTheValue_IsAChange)
{
	const gs::setting_int volume = settings.declare_int("volume", 10);
	BOOST_TEST(settings.set(volume, 20));
	take_all();
	BOOST_TEST(settings.reset(volume.id));
	BOOST_TEST(volume.get() == 10);
	BOOST_TEST_REQUIRE(take_all().size() == 1u);
}

BOOST_AUTO_TEST_CASE(DescribeShowsTheSourceOfTheValue_AndItsMeta)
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

BOOST_AUTO_TEST_CASE(TheEventGoesOncePerFrame_ToEveryWorldOfTheLayer)
{
	gs::bind_settings_to_layer(settings, *layer);
	world("play", "a", layer);
	world("play", "b", layer);
	scn::scene_layer& other = mgr.create_layer();
	world("other", "c", &other);

	std::vector<std::string> heard;
	auto sub = mgr.subscribe<gs::setting_changed>({}, [&](ecs::bus_context& ctx, const ecs::envelope<gs::setting_changed>& e) {
		heard.push_back(std::string{ ctx.set() } + "/" + std::string{ ctx.world() } + ":" + e.payload.name);
	});

	const gs::setting_int volume = settings.declare_int("volume", 10);
	const gs::setting_bool mute = settings.declare_bool("mute", false);
	settings.set(volume, 20);
	settings.set(volume, 30);
	settings.set(mute, true);
	gs::deliver_setting_changes(mgr);
	mgr.update(one_frame);
	std::ranges::sort(heard);
	BOOST_TEST((heard == std::vector<std::string>{ "play/a:mute", "play/a:volume", "play/b:mute", "play/b:volume" }));

	heard.clear();
	gs::deliver_setting_changes(mgr);
	mgr.update(one_frame);
	BOOST_TEST(heard.empty());
}

BOOST_AUTO_TEST_CASE(AWorldMadeAfterTheChange_DoesNotHearIt_ButGenerationTellsIt)
{
	gs::bind_settings_to_layer(settings, *layer);
	world("play", "early", layer);
	std::vector<std::string> heard;
	auto sub = mgr.subscribe<gs::setting_changed>({}, [&](ecs::bus_context& ctx, const ecs::envelope<gs::setting_changed>&) {
		heard.push_back(std::string{ ctx.world() });
	});
	const gs::setting_int volume = settings.declare_int("volume", 10);
	settings.set(volume, 20);
	gs::deliver_setting_changes(mgr);
	world("play", "late", layer);
	mgr.update(one_frame);
	BOOST_TEST((heard == std::vector<std::string>{ "early" }));
	BOOST_TEST(settings.generation() == 1u);
}

BOOST_AUTO_TEST_SUITE_END()
