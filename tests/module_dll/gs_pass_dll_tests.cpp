#include <boost/test/unit_test.hpp>
#include "../module_pass_scene.hpp"
#include <snk/application/app_module_source.h>
#include <snk/render/rnd_pipeline_pass_registry.h>
#include <filesystem>
#include <memory>
#include <stdexcept>

// The code pass of a module in its own library (test_pass_dll.cpp, #1627): after the unload the library is out of the
// process, so a pass, a type or a deleter of it that the renderer still held would crash the frames that follow.

// Whether the library is still mapped; in app_module_dll_tests.cpp.
namespace test_util { bool resident(const std::filesystem::path& file); }

namespace {

const std::filesystem::path g_pass_path{ SNK_TEST_PASS_DLL_PATH };
const std::filesystem::path g_failing_path{ SNK_TEST_PASS_DLL_FAILING_PATH };

struct pass_dll_fixture : test_util::module_pass_scene
{
	void load(const std::filesystem::path& library)
	{
		loader.load(std::make_unique<app::modules::native_library_source>(library, library.parent_path()), storage);
	}
};

}

BOOST_FIXTURE_TEST_SUITE(GsPassDllTests, pass_dll_fixture)

BOOST_AUTO_TEST_CASE(FramesGoOnAfterTheLibraryOfAPassIsUnloaded_AndThePassIsBackWithIt)
{
	for (int round = 0; round < 2; ++round) {
		load(g_pass_path);
		BOOST_TEST(passes_of_a_frame() == 3u);
		BOOST_TEST(problem_codes().empty());

		loader.unload("test_pass_dll", storage);
		BOOST_TEST(!test_util::resident(g_pass_path));
		BOOST_TEST(passes_of_a_frame() == 2u);
		BOOST_TEST(problem_codes() == no_type, boost::test_tools::per_element());
	}
}

BOOST_AUTO_TEST_CASE(ALibraryThatFailsAfterItRegisteredItsPass_LeavesNothingOfIt)
{
	BOOST_TEST(passes_of_a_frame() == 2u);
	BOOST_CHECK_THROW(load(g_failing_path), std::logic_error);
	BOOST_TEST(!test_util::resident(g_failing_path));
	BOOST_TEST(!storage.require<rnd::render_system>().pass_registry().find("game.outline"));
	BOOST_TEST(passes_of_a_frame() == 2u);
}

// The first step of a host's exit: the modules shut down in reverse order, the renderer goes later.
BOOST_AUTO_TEST_CASE(TheShutdownOfAllModules_TakesThePassTypeOutOfTheRenderer_BeforeTheLibraryIsClosed)
{
	load(g_pass_path);
	BOOST_TEST(passes_of_a_frame() == 3u);
	loader.shutdown_all_services(storage);
	BOOST_TEST(test_util::resident(g_pass_path));
	BOOST_TEST(!render().pass_registry().find("game.outline"));
	BOOST_TEST(passes_of_a_frame() == 2u);
}

BOOST_AUTO_TEST_SUITE_END()
