#include <boost/test/unit_test.hpp>
#include "../module_pass_scene.hpp"
#include <snk/application/app_module_source.h>
#include <snk/core/core_project_modules.h>
#include <snk/render/rnd_pipeline_pass_registry.h>
#include <filesystem>
#include <functional>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

// The code pass of a module in its own library (test_pass_dll.cpp, #1627): after the unload the library is out of the
// process, so a pass, a type or a deleter of it that the renderer still held would crash the frames that follow.

// Whether the library is still mapped; in app_module_dll_tests.cpp.
namespace test_util { bool resident(const std::filesystem::path& file); }

namespace {

const std::filesystem::path g_pass_path{ SNK_TEST_PASS_DLL_PATH };
const std::filesystem::path g_failing_path{ SNK_TEST_PASS_DLL_FAILING_PATH };
const std::filesystem::path g_other_schema_path{ SNK_TEST_PASS_DLL_OTHER_SCHEMA_PATH };

struct pass_dll_fixture : test_util::module_pass_scene
{
	static std::unique_ptr<app::modules::module_source> source(const std::filesystem::path& library)
	{
		return std::make_unique<app::modules::native_library_source>(library, library.parent_path());
	}

	void load(const std::filesystem::path& library) { loader.load(source(library), storage); }

	core::reload_report reload(const std::filesystem::path& next, const std::filesystem::path& previous)
	{
		return host.reload("test_pass_dll", source(next), [previous] { return source(previous); });
	}

	core::project_module_host host{ loader, storage, core::project_modules_options{} };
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

BOOST_AUTO_TEST_CASE(AReloadIntoABuildWithAnotherSchema_LeavesThePassOut_UntilTheFileHasItsParams)
{
	load(g_pass_path);
	BOOST_TEST(passes_of_a_frame() == 3u);

	const core::reload_report report = reload(g_other_schema_path, g_pass_path);
	BOOST_CHECK_MESSAGE(report.status == core::reload_status::reloaded, report.message);
	BOOST_TEST(!test_util::resident(g_pass_path));
	BOOST_TEST(passes_of_a_frame() == 2u);
	BOOST_TEST(problem_codes() == std::vector<std::string>{ "pipeline/invalid_param" }, boost::test_tools::per_element());

	std::string text{ outlined };
	const std::string_view old_param = R"("width":2)";
	text.replace(text.find(old_param), old_param.size(), R"("thickness":2)");
	change(text);
	BOOST_TEST(passes_of_a_frame() == 3u);
	BOOST_TEST(problem_codes().empty());
}

BOOST_AUTO_TEST_CASE(AReloadThatIsRolledBack_DrawsWithThePassOfThePreviousBuild)
{
	load(g_pass_path);
	BOOST_TEST(passes_of_a_frame() == 3u);

	const core::reload_report report = reload(g_failing_path, g_pass_path);
	BOOST_CHECK_MESSAGE(report.status == core::reload_status::rolled_back, report.message);
	BOOST_TEST(!test_util::resident(g_failing_path));
	BOOST_TEST(passes_of_a_frame() == 3u);
	BOOST_TEST(problem_codes().empty());
}

BOOST_AUTO_TEST_CASE(AReloadThatLosesTheModule_DrawsWithoutItsPass)
{
	load(g_pass_path);
	BOOST_TEST(passes_of_a_frame() == 3u);

	const core::reload_report report = reload(g_failing_path, g_failing_path);
	BOOST_CHECK_MESSAGE(report.status == core::reload_status::lost, report.message);
	BOOST_TEST(!test_util::resident(g_pass_path));
	BOOST_TEST(!test_util::resident(g_failing_path));
	BOOST_TEST(passes_of_a_frame() == 2u);
	BOOST_TEST(problem_codes() == no_type, boost::test_tools::per_element());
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
