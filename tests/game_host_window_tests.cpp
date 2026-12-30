#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include "game_host_module.h"
#include <snk/common/ds/ds_task_system.hpp>
#include <snk/config/cfg_variables.h>
#include <snk/game/gs_first_picture.h>
#include <snk/project/prj_project.h>
#include <snk/render/rnd_frame_context.h>
#include <snk/resource/res_system.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_scene_switch.h>
#include <snk/window/wnd_null_window_system.h>
#include <chrono>
#include <cstddef>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

namespace {
	struct host_window_fixture : test_util::null_engine_fixture
	{
		host_window_fixture()
			: null_engine_fixture(false)
		{
			// core_module puts the task_system into the storage; here the fixture owns it, so the storage only refers to it.
			storage.attach(std::shared_ptr<ds::task_system>(std::shared_ptr<void>{}, &tasks));
		}

		~host_window_fixture()
		{
			module.shutdown_services(storage);
			storage.destruct<ds::task_system>();
		}

		const wnd::null_window& window()
		{
			return dynamic_cast<const wnd::null_window&>(*storage.require<wnd::window_system>().get_active_window());
		}

		snk::game_host::game_host_module module;
	};
}

BOOST_FIXTURE_TEST_SUITE(GameHostWindow, host_window_fixture)

BOOST_AUTO_TEST_CASE(TheWindowOfAGameHasTheNameOfItsProject)
{
	storage.construct<prj::project_context>().data.name = "\xD0\x98\xD0\xB3\xD1\x80\xD0\xB0";
	module.register_services(storage);
	module.initialize_services(storage);
	BOOST_TEST(window().get_title() == "\xD0\x98\xD0\xB3\xD1\x80\xD0\xB0");
}

// #2195
BOOST_AUTO_TEST_CASE(TheWaitForAPicture_IsOfTheLaunch_ThenOfTheProject)
{
	module.register_services(storage);
	const auto seconds = [this] { return snk::game_host::first_picture_wait(storage).count(); };
	BOOST_TEST(seconds() == 5.f);
	storage.construct<prj::project_context>().first_picture_wait = 2.f;
	BOOST_TEST(seconds() == 2.f);
	cfg::set_variable("game/first_picture_wait_seconds", "0");
	BOOST_TEST(seconds() == 0.f);
	cfg::set_variable("game/first_picture_wait_seconds", "-1");
	BOOST_TEST(seconds() == 2.f);
}

BOOST_AUTO_TEST_CASE(AGameWithoutAWindow_DoesNotWait)
{
	module.register_services(storage);
	BOOST_TEST(!snk::game_host::shows_pictures(storage));
}

BOOST_AUTO_TEST_CASE(EveryLevelTheGameGoesTo_WaitsForItsPicture)
{
	module.register_services(storage);
	auto& contexts = storage.require<scn::context_manager>();
	entt::registry& menu = contexts.create_context("level", "menu", scn::context_kind::level).state();
	snk::game_host::hold_pictures(storage);
	const auto& picture = storage.require<gs::first_picture>();
	const res::tag round{ "memory://host/round.desc" };
	const std::string text = R"({"__type":"level_desc","name":"round","worlds":[{"__type":"world_desc","name":"round","systems":[]}]})";
	std::vector<std::byte> bytes(text.size());
	std::memcpy(bytes.data(), text.data(), text.size());
	BOOST_REQUIRE(storage.require<res::resource_system>().store(round, bytes));
	BOOST_REQUIRE(scn::request_level(menu, round));
	bool stood = false;
	contexts.set_mode("level", ecs::run_mode::play);
	for (int i = 0; i < 30 && picture.shows() != gs::first_picture::screen::picture; ++i) {
		contexts.update(std::chrono::duration<float>(0.f));
		stood = stood || (contexts.level_set().has("round") && contexts.level_set().mode() == ecs::run_mode::pause);
		test_util::pump(tasks);
		rnd::frame_context drawn;
		drawn.backbuffer_size = { 64, 64 };
		storage.require<gs::first_picture>().frame_drawn(drawn);
	}
	BOOST_TEST(stood);
	BOOST_TEST((picture.shows() == gs::first_picture::screen::picture));
	BOOST_TEST((contexts.level_set().mode() == ecs::run_mode::play));
}

BOOST_AUTO_TEST_SUITE_END()
