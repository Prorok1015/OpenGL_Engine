#include <boost/test/unit_test.hpp>
#include "test_module_env.hpp"

#include <snk/application/app_frame_stage.h>
#include <snk/config/cfg_variables.h>
#include <snk/ecs/ecs_bus.hpp>
#include <snk/ecs/ecs_bus_context.hpp>
#include <snk/game/gs_engine_frame_stages.h>
#include <snk/game/gs_game_module.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/scn_event_subscriptions.h>
#include <snk/scene/scn_localization.h>
#include <snk/scene/scn_scene_layer.h>

#include <algorithm>
#include <chrono>
#include <string>
#include <vector>

// loc::strings_changed reaches every world through the update stage, and a game module reads the strings (#1965).

namespace {

std::vector<std::string> g_module_heard;

class strings_game_module final : public gs::game_module {
public:
	std::string_view name() const override { return "strings_game"; }
	std::vector<std::string_view> depends_on() const override { return {}; }

protected:
	void register_content(scn::scene_layer&, ds::app_data_storage& data) override
	{
		auto& context = data.require<gs::module_context>();
		context.subscribe<loc::strings_changed>({}, [&context](ecs::bus_context&, const ecs::envelope<loc::strings_changed>& e) {
			std::string play;
			context.localization().format(play, "play");
			g_module_heard.push_back(std::string{ e.payload.language } + ":" + play);
		});
	}
};

struct strings_fixture : test_util::module_env {
	strings_fixture()
	{
		loc::open_language_setting();
		g_module_heard.clear();
		root.attach(test_util::borrowed(tasks));
		put_table("ui.en.strings.desc", "en", "Play");
		put_table("ui.ru.strings.desc", "ru", "Играть");
		const res::tag manifest = put("localization.desc", R"({ "__type": "localization_desc", "base": "en", "languages": [
			{ "code": "en", "name": "English", "tables": ["memory://t/ui.en.strings.desc"] },
			{ "code": "ru", "name": "Русский", "tables": ["memory://t/ui.ru.strings.desc"] } ] })");
		root.construct<loc::localization>(*rs, manifest, "en");
		gs::register_scene_frame_stages(stages);
	}

	~strings_fixture()
	{
		cfg::clear_layer_value(cfg::value_layer::user, loc::k_language_setting);
		cfg::set_variable(loc::k_language_setting, "");
		cfg::clear_layer_value(cfg::value_layer::cli, loc::k_language_setting);
	}

	void put_table(std::string_view name, std::string_view language, std::string_view play)
	{
		std::string text = R"({ "__type": "string_table_desc", "language": ")";
		text.append(language).append(R"(", "strings": { "play": ")").append(play).append(R"(" } })");
		put(name, text);
	}

	loc::localization& strings() { return root.require<loc::localization>(); }

	void frames(int count)
	{
		app::stage_context frame{ root, std::chrono::duration<float>(0.001f) };
		for (int i = 0; i < count; ++i) {
			stages.run(frame);
			pump();
		}
	}

	void add_world(std::string_view set_name, std::string_view world)
	{
		scn::scene_layer* layer = contexts().game_layer();
		auto* found = contexts().find_set(set_name);
		auto& set = found ? *found : contexts().create_set(set_name, layer);
		set.add_systems(set.create_context(world, set.acquire_free_id()), {}, layer->systems());
	}

	app::frame_stage_registry stages;
};

}

BOOST_FIXTURE_TEST_SUITE(GsStringsChangedTests, strings_fixture)

BOOST_AUTO_TEST_CASE(EveryWorldOfEverySetHearsAChangeOnce)
{
	add_world("watch_a", "one");
	add_world("watch_a", "two");
	add_world("watch_b", "three");
	std::vector<std::string> heard;
	ecs::connection subscription = contexts().game_layer()->subscriptions().subscribe<loc::strings_changed>({},
		[&heard](ecs::bus_context& context, const ecs::envelope<loc::strings_changed>&) {
			heard.push_back(std::string{ context.set() } + "/" + std::string{ context.world() });
		});

	frames(8);
	std::ranges::sort(heard);
	BOOST_TEST((heard == std::vector<std::string>{ "watch_a/one", "watch_a/two", "watch_b/three" }));

	heard.clear();
	BOOST_REQUIRE(strings().set_language("ru"));
	frames(8);
	BOOST_TEST(heard.size() == 3u);
	subscription.disconnect();
}

BOOST_AUTO_TEST_CASE(AModuleReadsAString_ChangesTheLanguageAndHearsIt)
{
	loader.load(std::make_unique<strings_game_module>(), root);
	add_world("watch", "w");
	frames(8);
	BOOST_TEST((g_module_heard == std::vector<std::string>{ "en:Play" }));

	BOOST_REQUIRE(strings().set_language("ru"));
	frames(8);
	BOOST_TEST((g_module_heard == std::vector<std::string>{ "en:Play", "ru:Играть" }));
	loader.unload("strings_game", root);
}

BOOST_AUTO_TEST_SUITE_END()
