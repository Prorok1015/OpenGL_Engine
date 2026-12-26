#include <boost/test/unit_test.hpp>
#include "../null_engine_fixture.hpp"
#include <snk/application/app_module_layer.h>
#include <snk/application/app_module_loader.hpp>
#include <snk/application/app_module_source.h>
#include <snk/game/gs_game_module.h>
#include <snk/render/rnd_render_system.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/scene/level/scn_context_manager.h>
#include <filesystem>
#include <memory>

// The pictures of a module in its own library (test_image_dll.cpp, #1825): after the unload nothing of them is left, and what
// was still under way finishes without the library.

// Whether the library is still mapped; in app_module_dll_tests.cpp.
namespace test_util { bool resident(const std::filesystem::path& file); }

namespace {

const std::filesystem::path g_image_path{ SNK_TEST_IMAGE_DLL_PATH };
const res::tag g_decoding{ "memory://runtime/test_image_dll/%module/decoding.png" };
const res::tag g_generated{ "memory://runtime/test_image_dll/%module/generated.png" };

struct image_dll_fixture : test_util::null_engine_fixture
{
	image_dll_fixture()
		: null_engine_fixture(false)
		, textures(storage.require<rnd::render_system>().get_texture_manager())
	{
		if (!storage.has_value<ds::task_system>()) {
			storage.attach(std::shared_ptr<ds::task_system>(std::shared_ptr<void>{}, &tasks));
		}
		storage.construct<app::modules::module_layer_factory, gs::game_layer_factory>(storage.require<scn::context_manager>(), &tasks);
		textures.set_decode_tasks(&tasks);
	}

	~image_dll_fixture() { loader.shutdown_all_services(storage); }

	void load()
	{
		loader.load(std::make_unique<app::modules::native_library_source>(g_image_path, g_image_path.parent_path()), storage);
	}

	bool ready(const res::tag& image) const { return textures.is_ready(textures.id_of(image)); }

	rnd::texture_manager& textures;
	app::modules::module_loader loader;
};

}

BOOST_FIXTURE_TEST_SUITE(GsImageDllTests, image_dll_fixture)

BOOST_AUTO_TEST_CASE(AnUnloadInTheMiddleOfADecode_LeavesNoPictureOfTheModule)
{
	for (int round = 0; round < 2; ++round) {
		textures.begin_upload_frame();
		load();
		BOOST_REQUIRE(textures.id_of(g_decoding).is_valid());
		BOOST_TEST(!ready(g_decoding));

		loader.unload("test_image_dll", storage);
		BOOST_TEST(!test_util::resident(g_image_path));
		test_util::pump(tasks);
		textures.end_upload_frame();
		BOOST_TEST(!ready(g_decoding));
		BOOST_TEST(textures.has_failed(textures.id_of(g_decoding)));
		// The unload ran the continuation, so it was registered, and released after it.
		BOOST_REQUIRE(textures.id_of(g_generated).is_valid());
		BOOST_TEST(!ready(g_generated));
		BOOST_TEST(textures.stats().cpu_copy_bytes == 0u);
	}
}

// #1898: at exit the library is closed while the renderer still has frames of work and its own shutdown ahead.
BOOST_AUTO_TEST_CASE(TheShutdownOfAllModulesInTheMiddleOfADecode_LeavesNoPictureOfTheClosedLibrary)
{
	textures.begin_upload_frame();
	load();
	BOOST_REQUIRE(textures.id_of(g_decoding).is_valid());

	loader.shutdown_all_services(storage);
	BOOST_TEST(!test_util::resident(g_image_path));
	test_util::pump(tasks);
	textures.end_upload_frame();
	BOOST_TEST(!ready(g_decoding));
	BOOST_TEST(!ready(g_generated));
}

BOOST_AUTO_TEST_CASE(ThePicturesOfALoadedModule_AreDrawn_AndGoWithIt)
{
	textures.begin_upload_frame();
	load();
	test_util::pump(tasks);
	textures.end_upload_frame();
	BOOST_TEST(ready(g_decoding));
	BOOST_TEST(ready(g_generated));

	loader.unload("test_image_dll", storage);
	BOOST_TEST(!test_util::resident(g_image_path));
	BOOST_TEST(!ready(g_decoding));
	BOOST_TEST(!ready(g_generated));
}

BOOST_AUTO_TEST_SUITE_END()
