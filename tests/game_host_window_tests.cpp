#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include "game_host_module.h"
#include <snk/common/ds/ds_task_system.hpp>
#include <snk/project/prj_project.h>
#include <snk/window/wnd_null_window_system.h>
#include <memory>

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

BOOST_AUTO_TEST_SUITE_END()
