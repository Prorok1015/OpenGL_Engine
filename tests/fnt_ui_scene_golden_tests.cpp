#include <boost/test/unit_test.hpp>

#include "ui_sandbox_scene.hpp"
#include "text_golden.hpp"
#include <snk/desc/desc_system.h>
#include <snk/driver/rnd_driver_interface.h>
#include <snk/font_rasterizer/fnt_font_support.h>
#include <snk/font_rasterizer/fnt_glyph_rasterizer.h>
#include <snk/render/rnd_pipeline_desc.h>
#include <snk/render/rnd_render_system.h>
#include <snk/render/text/rnd_glyph_atlas_feeder.h>
#include <snk/render/text/rnd_text_services.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/window/wnd_window_system.h>

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <memory>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

// #1638: the sandbox's UI scene on a real GL driver against reference pictures, at both acceptance resolutions and UI
// scales. Off by default, with the other GL pictures; CI runs them under Xvfb.

namespace
{
	namespace tt = boost::unit_test;
	namespace golden = test_util::text_golden;
	using test_util::k_settle_frames;

	// The textures, the fonts and the glyphs of the first screen are all in after these.
	constexpr int k_frames = 60;

	struct ui_scene_picture_fixture : test_util::ui_scene_input_fixture
	{
		ui_scene_picture_fixture() : ui_scene_input_fixture(test_util::fixture_window::real)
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

		const res::tag target{ res::tag::memory, "ui_scene_picture" };

		void show(glm::ivec2 size, float player_scale)
		{
			open(size, player_scale, target);
			frames(k_frames);
		}

		golden::picture read(const res::tag& tag, glm::ivec2 size)
		{
			auto& textures = storage.require<rnd::render_system>().get_texture_manager();
			const rnd::driver::texture_handle handle = textures.binding(textures.id_of(tag)).handle;
			BOOST_REQUIRE_MESSAGE(static_cast<bool>(handle), "no texture " << tag.view());
			const std::vector<std::byte> rows = storage.require<rnd::render_system>().get_driver()->read_texture(handle, { 0, 0, size });
			const std::size_t row = static_cast<std::size_t>(size.x) * 4;
			BOOST_REQUIRE_EQUAL(rows.size(), row * size.y);
			golden::picture out;
			out.size = size;
			out.rgba.resize(rows.size());
			for (int y = 0; y < size.y; ++y) {
				std::memcpy(out.rgba.data() + row * y, rows.data() + row * (size.y - 1 - y), row);
			}
			return out;
		}

		static bool one_colour(const golden::picture& shown)
		{
			return std::ranges::equal(std::span(shown.rgba).subspan(4), std::span(shown.rgba).first(shown.rgba.size() - 4));
		}

		// What a person needs to tell where the picture was lost: the world's own target, and what the renderer refused.
		void report_empty_frame(const golden::picture& shown)
		{
			const auto& hud = state_of("hud");
			const entt::entity camera = hud.view<const scn::camera_component>().front();
			const glm::ivec2 size = hud.get<scn::camera_component>(camera).m_viewport.size;
			const golden::picture own = read(res::tag{ res::tag::memory, "__ui_scene_hud" }, size);
			golden::write_png(std::filesystem::path("ui_scene_review") / "empty_window.png", shown);
			golden::write_png(std::filesystem::path("ui_scene_review") / "empty_hud_target.png", own);
			std::string problems;
			for (const auto& problem : storage.require<rnd::render_system>().pipeline_problems()) problems += "\n  " + problem.message;
			BOOST_TEST_MESSAGE("window pixel " << +static_cast<std::uint8_t>(shown.rgba[0]) << ' ' << +static_cast<std::uint8_t>(shown.rgba[1])
				<< ' ' << +static_cast<std::uint8_t>(shown.rgba[2]) << ' ' << +static_cast<std::uint8_t>(shown.rgba[3])
				<< "; hud target " << size.x << 'x' << size.y << (one_colour(own) ? " of one colour" : " has a picture")
				<< "; ui rects " << hud.view<const scn::ui_rect>().size() << problems);
		}

		golden::picture picture()
		{
			BOOST_TEST(validating_driver()->state().total() == 0u);
			golden::picture out = read(target, window);
			// Nothing was drawn: not a picture to compare with, nor one to take as a reference.
			if (one_colour(out)) {
				report_empty_frame(out);
				BOOST_FAIL("the frame is of one colour");
			}
			return out;
		}

		void check(glm::ivec2 size, float player_scale, const std::string& name)
		{
			show(size, player_scale);
			golden::check(name, picture());
		}

		// A picture for a person to look at, compared with nothing: CI uploads ui_scene_review/.
		void keep_for_review(const std::string& name)
		{
			frames(k_settle_frames);
			golden::write_png(std::filesystem::path("ui_scene_review") / (name + ".png"), picture());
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

BOOST_AUTO_TEST_CASE(UiScene_ReviewFrames, * tt::disabled())
{
	show({ 1920, 1080 }, 1.f);

	move_to(middle(hud_node("cards")));
	frames(2);
	for (int i = 0; i < 12; ++i) {
		send(core::inp::scroll_move_event{ glm::vec2{ 0.f, -1.f } });
		frames(1);
	}
	// A card that is whole under the cursor after the scroll.
	left(core::inp::KEY_ACTION::DOWN);
	frames(1);
	left(core::inp::KEY_ACTION::UP);
	keep_for_review("01_scrolled_with_a_chosen_card");

	click(hud_node("open_dialog"));
	keep_for_review("02_dialog");
}

BOOST_AUTO_TEST_SUITE_END()
