#include <boost/test/unit_test.hpp>

#include "ui_sandbox_scene.hpp"
#include "text_golden.hpp"
#include <snk/desc/desc_system.h>
#include <snk/driver/rnd_driver_interface.h>
#include <snk/font_rasterizer/fnt_font_support.h>
#include <snk/font_rasterizer/fnt_glyph_rasterizer.h>
#include <snk/render/rnd_render_system.h>
#include <snk/render/text/rnd_glyph_atlas_feeder.h>
#include <snk/render/text/rnd_text_services.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/window/wnd_window_system.h>

#include <cstddef>
#include <cstring>
#include <memory>
#include <stop_token>
#include <string>
#include <vector>

// #1638: the sandbox's UI scene on a real GL driver against reference pictures, at both acceptance resolutions and UI
// scales. Off by default, with the other GL pictures; CI runs them under Xvfb.

namespace
{
	namespace tt = boost::unit_test;
	namespace golden = test_util::text_golden;

	// The textures, the fonts and the glyphs of the first screen are all in after these.
	constexpr int k_frames = 60;

	struct ui_scene_picture_fixture : test_util::ui_scene_fixture
	{
		ui_scene_picture_fixture() : ui_scene_fixture(test_util::fixture_window::real)
		{
			const auto window = storage.require<wnd::window_system>().get_active_window();
			BOOST_REQUIRE_MESSAGE(window && window->gl_surface_ptr(), "no window with a GL surface: run under a display");
			fnt::register_font_support(storage.require<res::resource_system>(), storage.require<desc::desc_system>());
			storage.require<rnd::text_services>().set_glyph_rasterizer(std::make_shared<fnt::freetype_glyph_rasterizer>(),
				[](rnd::glyph_atlas_feeder::batch_work work, rnd::glyph_atlas_feeder::batch_done done) {
					done(work(std::stop_token{}));
				});
		}

		~ui_scene_picture_fixture()
		{
			storage.require<rnd::text_services>().set_glyph_rasterizer(nullptr, {});
			fnt::unregister_font_support(storage.require<res::resource_system>());
		}

		void check(glm::ivec2 size, float player_scale, const std::string& name)
		{
			const res::tag target{ res::tag::memory, "ui_scene_picture" };
			load_scene(size, player_scale, target);
			for (int i = 0; i < k_frames; ++i) {
				test_util::pump(tasks);
				BOOST_REQUIRE_EQUAL(run_frames(1), 1);
			}
			BOOST_TEST(validating_driver()->state().total() == 0u);
			auto& textures = storage.require<rnd::render_system>().get_texture_manager();
			const rnd::driver::texture_handle handle = textures.binding(textures.id_of(target)).handle;
			BOOST_REQUIRE(static_cast<bool>(handle));
			const std::vector<std::byte> rows = storage.require<rnd::render_system>().get_driver()->read_texture(handle, { 0, 0, size });
			const std::size_t row = static_cast<std::size_t>(size.x) * 4;
			BOOST_REQUIRE_EQUAL(rows.size(), row * size.y);
			golden::picture picture;
			picture.size = size;
			picture.rgba.resize(rows.size());
			for (int y = 0; y < size.y; ++y) {
				std::memcpy(picture.rgba.data() + row * y, rows.data() + row * (size.y - 1 - y), row);
			}
			golden::check(name, picture);
		}
	};
}

BOOST_FIXTURE_TEST_SUITE(AppEngineGlPictureTests, ui_scene_picture_fixture)

BOOST_AUTO_TEST_CASE(UiScene_1920x1080_100, * tt::disabled())
{
	check({ 1920, 1080 }, 1.f, "ui_scene_1920x1080_100");
}

BOOST_AUTO_TEST_CASE(UiScene_1920x1080_150, * tt::disabled())
{
	check({ 1920, 1080 }, 1.5f, "ui_scene_1920x1080_150");
}

BOOST_AUTO_TEST_CASE(UiScene_1280x800_100, * tt::disabled())
{
	check({ 1280, 800 }, 1.f, "ui_scene_1280x800_100");
}

BOOST_AUTO_TEST_CASE(UiScene_1280x800_150, * tt::disabled())
{
	check({ 1280, 800 }, 1.5f, "ui_scene_1280x800_150");
}

BOOST_AUTO_TEST_SUITE_END()
