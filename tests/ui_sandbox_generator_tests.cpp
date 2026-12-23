#include <boost/test/unit_test.hpp>

#include "generator.h"
#include "ui_sandbox_scene.hpp"
#include <snk/application/app_module_layer.h>
#include <snk/application/app_module_loader.hpp>
#include <snk/game/gs_game_module.h>
#include <snk/render/rnd_render_system.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/scene/ui/scn_ui_layout.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

// The sandbox's generator level (#1825) without GL: a module asks for a picture, waits, shows it, fails and asks again.

namespace
{
	// What the test service was asked, across the worlds of a case.
	std::vector<sandbox::picture_request> g_asked;

	class generator_module final : public gs::game_module
	{
	public:
		std::string_view name() const override { return "generator_game"; }
		std::vector<std::string_view> depends_on() const override { return {}; }

	protected:
		void register_content(scn::scene_layer& layer, ds::app_data_storage& data) override
		{
			sandbox::register_generator_system(layer.systems(), data.require<gs::module_context>(),
				[](const sandbox::picture_request& request, ds::task_context& task) {
					g_asked.push_back(request);
					return sandbox::draw_test_picture(request, task, std::chrono::milliseconds{ 0 });
				});
		}
	};

	struct generator_fixture : test_util::ui_scene_input_fixture
	{
		generator_fixture()
			: textures(storage.require<rnd::render_system>().get_texture_manager())
		{
			g_asked.clear();
			if (!storage.has_value<ds::task_system>()) {
				storage.attach(std::shared_ptr<ds::task_system>(std::shared_ptr<void>{}, &tasks));
			}
			auto& contexts = storage.require<scn::context_manager>();
			storage.construct<app::modules::module_layer_factory, gs::game_layer_factory>(contexts, &tasks);
			loader.load(std::make_unique<generator_module>(), storage);
			level_path = "levels/generator.desc";
		}

		~generator_fixture() { loader.shutdown_all_services(storage); }

		std::string status() { return text_of(hud_node("status")); }
		bool disabled(std::string_view button) { return state_of("hud").get<scn::ui_capture>(hud_node(button)).disabled; }
		res::tag shown() { return state_of("hud").get<scn::ui_image>(hud_node("picture")).texture; }
		bool drawable(const res::tag& picture) { return picture.is_valid() && textures.is_ready(textures.id_of(picture)); }

		// A click up to the frame the level answers in: the tasks of a frame run before its systems, so what the click
		// asked for still waits.
		void click_and_wait_for(std::string_view button, std::string_view answer)
		{
			move_to(middle(hud_node(button)));
			frames(2);
			left(core::inp::KEY_ACTION::DOWN);
			frames(1);
			left(core::inp::KEY_ACTION::UP);
			for (int i = 0; i < test_util::k_settle_frames && !status().starts_with(answer); ++i) frames(1);
			BOOST_TEST_INFO("status: " << status());
			BOOST_REQUIRE(status().starts_with(answer));
		}

		void open_level() { open({ 1920, 1080 }, 1.f); }

		rnd::texture_manager& textures;
		app::modules::module_loader loader;
	};

	constexpr std::string_view k_waiting = "Ждём";
	constexpr std::string_view k_shown = "Готово";
	constexpr std::string_view k_failed = "Ошибка";
}

BOOST_FIXTURE_TEST_SUITE(UiSandboxGeneratorTests, generator_fixture)

BOOST_AUTO_TEST_CASE(TheLevel_AsksForItsFirstPicture_AndShowsIt)
{
	open_level();
	BOOST_TEST(status().starts_with(k_shown));
	BOOST_REQUIRE_EQUAL(g_asked.size(), 1u);
	BOOST_TEST(shown().view() == "memory://runtime/generator_game/level/generated");
	BOOST_TEST(drawable(shown()));
	BOOST_TEST(!disabled("create"));
	BOOST_TEST(disabled("retry"));
}

BOOST_AUTO_TEST_CASE(Create_Waits_ThenPutsTheNewPictureInThePlaceOfTheOld)
{
	open_level();
	const res::tag first = shown();
	const auto slot = textures.id_of(first);

	click_and_wait_for("create", k_waiting);
	BOOST_TEST(disabled("create"));
	BOOST_TEST(disabled("retry"));
	BOOST_TEST(g_asked.size() == 1u);
	BOOST_TEST(drawable(shown()));

	frames(2);
	BOOST_TEST(status().starts_with(k_shown));
	BOOST_REQUIRE_EQUAL(g_asked.size(), 2u);
	BOOST_TEST(g_asked[1].seed != g_asked[0].seed);
	BOOST_TEST(shown() == first);
	BOOST_CHECK(textures.id_of(shown()) == slot);
	BOOST_TEST(!disabled("create"));
}

BOOST_AUTO_TEST_CASE(ARefusal_IsToldAndKeepsThePicture_AndRetryAsksForTheSameOne)
{
	open_level();
	click(hud_node("refuse"));
	click_and_wait_for("create", k_waiting);
	frames(2);
	BOOST_TEST(status() == "Ошибка: генератор отказал");
	BOOST_TEST(!disabled("retry"));
	BOOST_TEST(drawable(shown()));

	click_and_wait_for("retry", k_waiting);
	frames(2);
	BOOST_TEST(status().starts_with(k_failed));

	click(hud_node("refuse"));
	click_and_wait_for("retry", k_waiting);
	frames(2);
	BOOST_TEST(status().starts_with(k_shown));
	BOOST_TEST(disabled("retry"));
	BOOST_REQUIRE_EQUAL(g_asked.size(), 4u);
	BOOST_TEST(g_asked[3].seed == g_asked[1].seed);
	BOOST_TEST(!g_asked[3].refuse);
}

// What ends the worlds of a set, Stop of Play among them, with a request still waiting.
BOOST_AUTO_TEST_CASE(TheEndOfTheLevelWhileItWaits_DropsTheRequestAndThePicture)
{
	open_level();
	const res::tag picture = shown();
	click_and_wait_for("create", k_waiting);
	storage.require<scn::context_manager>().level_set().clear();
	test_util::pump(tasks);
	BOOST_TEST(g_asked.size() == 1u);
	BOOST_TEST(!drawable(picture));
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_AUTO_TEST_SUITE(UiSandboxTestPictureTests)

BOOST_AUTO_TEST_CASE(ASeed_AlwaysGivesTheSamePicture_AnotherSeedAnother)
{
	ds::task_context task;
	const auto draw = [&task](std::uint32_t seed) { return sandbox::draw_test_picture({ .seed = seed }, task, std::chrono::milliseconds{ 0 }); };
	const sandbox::picture one = draw(1);
	BOOST_TEST(one.rgba.size() == static_cast<std::size_t>(one.size.x) * static_cast<std::size_t>(one.size.y) * 4);
	BOOST_CHECK(one.rgba == draw(1).rgba);
	BOOST_CHECK(one.rgba != draw(2).rgba);
}

BOOST_AUTO_TEST_CASE(AStopWhileItDraws_EndsIt)
{
	std::stop_source stop;
	ds::task_context task;
	task.stop = stop.get_token();
	stop.request_stop();
	BOOST_CHECK_THROW(sandbox::draw_test_picture({ .seed = 1 }, task, std::chrono::milliseconds{ 0 }), ds::task_cancelled);
}

BOOST_AUTO_TEST_SUITE_END()
