#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include <snk/font_rasterizer/fnt_font_support.h>
#include <snk/font_rasterizer/fnt_glyph_rasterizer.h>
#include <snk/desc/desc_system.h>
#include <snk/driver/rnd_driver_interface.h>
#include <snk/render/rnd_render_system.h>
#include <snk/render/text/rnd_glyph_atlas_feeder.h>
#include <snk/render/text/rnd_text_geometry.h>
#include <snk/render/text/rnd_text_services.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_text.h>
#include <snk/window/wnd_window_system.h>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <memory>
#include <memory_resource>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

// #1787: a glyph is drawn over its whole atlas cell, so the letter inside takes the size and the place the font's
// metrics give it. The shipped Noto Sans and the FreeType rasterizer: a fake one has no field around its glyphs.

namespace
{
	namespace tt = boost::unit_test;

	struct real_font_fixture : test_util::null_engine_fixture
	{
		explicit real_font_fixture(test_util::fixture_window window = test_util::fixture_window::null)
			: null_engine_fixture(true, {}, {}, window)
		{
			fnt::register_font_support(storage.require<res::resource_system>(), storage.require<desc::desc_system>());
			text().set_glyph_rasterizer(rasterizer,
				[](rnd::glyph_atlas_feeder::batch_work work, rnd::glyph_atlas_feeder::batch_done done) {
					done(work(std::stop_token{}));
				});
		}

		~real_font_fixture()
		{
			text().set_glyph_rasterizer(nullptr, {});
			fnt::unregister_font_support(storage.require<res::resource_system>());
		}

		rnd::text_services& text() { return storage.require<rnd::text_services>(); }

		std::shared_ptr<const rnd::text_layout> layout_of(std::string_view value, float size)
		{
			rnd::text_request request;
			request.text = value;
			request.size = size;
			std::shared_ptr<const rnd::text_layout> out;
			for (int round = 0; round < 8; ++round) {
				out = text().layout(text().default_font(), request, std::pmr::get_default_resource());
				if (out->run.status == rnd::layout_status::ok && !out->stale) break;
				test_util::pump(tasks);
			}
			BOOST_REQUIRE(out->run.status == rnd::layout_status::ok);
			return out;
		}

		std::shared_ptr<const fnt::freetype_glyph_rasterizer> rasterizer = std::make_shared<fnt::freetype_glyph_rasterizer>();
	};

	std::vector<std::byte> noto_sans()
	{
		std::ifstream in(std::string{ SNK_CORE_RES_DIR } + "/fonts/NotoSans-Regular.ttf", std::ios::binary);
		const std::vector<char> raw{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
		BOOST_REQUIRE(!raw.empty());
		const auto* bytes = reinterpret_cast<const std::byte*>(raw.data());
		return { bytes, bytes + raw.size() };
	}

	struct gl_glyph_fixture : real_font_fixture
	{
		gl_glyph_fixture() : real_font_fixture(test_util::fixture_window::real)
		{
			const auto window = storage.require<wnd::window_system>().get_active_window();
			BOOST_REQUIRE_MESSAGE(window && window->gl_surface_ptr(), "no window with a GL surface: run under a display");
		}
	};
}

BOOST_FIXTURE_TEST_SUITE(FntGlyphCellTests, real_font_fixture)

BOOST_AUTO_TEST_CASE(TheLetterInsideTheQuadOfItsCell_TakesTheBoxOfTheFontsMetrics)
{
	constexpr float size = 96.f;
	const auto layout = layout_of("Hig.Щ", size);
	BOOST_REQUIRE_EQUAL(layout->run.quads.size(), 5u);
	text().request_glyphs(*layout);
	text().tick();

	const std::vector<std::byte> font = noto_sans();
	const rnd::glyph_atlas_options& atlas = text().atlas().options();
	const float units_per_px = size / static_cast<float>(atlas.em_px);
	// The outline lies between the pixels of the field, so its edge is known to about a pixel of the raster.
	const float tolerance = 1.5f * units_per_px;
	for (const rnd::glyph_quad& quad : layout->run.quads) {
		BOOST_TEST_CONTEXT("glyph " << quad.glyph_index) {
			const rnd::glyph_request request{ .key = { .font = 1, .glyph = quad.glyph_index } };
			const auto made = rasterizer->rasterize(font, 0, { &request, 1 }, std::stop_token{});
			BOOST_REQUIRE_EQUAL(made.rasters.size(), 1u);
			const rnd::glyph_raster& raster = made.rasters.front();

			const rnd::glyph_cell* cell = text().glyph(*layout, quad);
			BOOST_REQUIRE(cell);
			BOOST_TEST((cell->size == raster.size));
			BOOST_TEST((cell->offset == raster.offset));

			glm::ivec2 low = raster.size;
			glm::ivec2 high{ 0 };
			for (int y = 0; y < raster.size.y; ++y) {
				for (int x = 0; x < raster.size.x; ++x) {
					if (raster.pixels[static_cast<std::size_t>(y) * raster.size.x + x] < 128) continue;
					low = glm::min(low, glm::ivec2{ x, y });
					high = glm::max(high, glm::ivec2{ x + 1, y + 1 });
				}
			}
			const rnd::text_glyph placed = rnd::glyph_over_cell(quad, *cell, size, atlas);
			const glm::vec2 ink_min = placed.position + glm::vec2(low) * units_per_px;
			const glm::vec2 ink_max = placed.position + glm::vec2(high) * units_per_px;
			BOOST_TEST(std::abs(ink_min.x - quad.position.x) <= tolerance);
			BOOST_TEST(std::abs(ink_min.y - quad.position.y) <= tolerance);
			BOOST_TEST(std::abs(ink_max.x - (quad.position.x + quad.extent.x)) <= tolerance);
			BOOST_TEST(std::abs(ink_max.y - (quad.position.y + quad.extent.y)) <= tolerance);
			BOOST_TEST(placed.ink_left == quad.position.x);
		}
	}
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_FIXTURE_TEST_SUITE(AppEngineGlPictureTests, gl_glyph_fixture)

// One unit a pixel; a cutout keeps the pixels inside the outline, so their box is the letter's.
BOOST_AUTO_TEST_CASE(ALetterOfTheShippedFont_IsAsHighAndWideAsItsMetrics, * tt::disabled())
{
	constexpr int side = 128;
	constexpr float size = 100.f;
	const res::tag target{ res::tag::memory, "gl_picture/letter" };
	auto& world = storage.require<scn::context_manager>().create_context("level", "letter", scn::context_kind::level);
	auto& reg = world.state();
	const entt::entity camera = reg.create();
	const glm::mat4 at = glm::translate(glm::mat4{ 1.f }, glm::vec3{ side * 0.5f, side * -0.5f, 1.f });
	reg.emplace<scn::local_transform>(camera, scn::local_transform{ at });
	reg.emplace<scn::world_transform>(camera, scn::world_transform{ at });
	auto& view = reg.emplace<scn::camera_component>(camera);
	view.projection = scn::camera_projection::ortho;
	view.ortho_size = static_cast<float>(side);
	view.near_distance = 0.1f;
	view.far_distance = 10.f;
	view.m_viewport = scn::viewport{ glm::ivec4{ 0, 0, side, side } };
	view.color_targets.push_back(target);

	const entt::entity label = reg.create();
	scn::text_component letter;
	letter.text = "H";
	letter.size = size;
	letter.color = { 1.f, 0.f, 0.f, 1.f };
	letter.render_mode = scn::text_render_mode::cutout;
	reg.emplace<scn::text_component>(label, std::move(letter));
	reg.emplace<scn::world_transform>(label, scn::world_transform{ glm::translate(glm::mat4{ 1.f }, glm::vec3{ 20.f, -10.f, 0.f }) });

	const rnd::glyph_quad metrics = layout_of("H", size)->run.quads.at(0);
	constexpr int frames = 16;
	BOOST_REQUIRE_EQUAL(run_frames(frames), frames);
	BOOST_TEST(validating_driver()->state().total() == 0u);
	auto& textures = storage.require<rnd::render_system>().get_texture_manager();
	const rnd::driver::texture_handle picture = textures.binding(textures.id_of(target)).handle;
	BOOST_REQUIRE(static_cast<bool>(picture));
	const auto pixels = storage.require<rnd::render_system>().get_driver()->read_texture(picture, { 0, 0, side, side });
	BOOST_REQUIRE_EQUAL(pixels.size(), static_cast<std::size_t>(side) * side * 4);

	glm::ivec2 low{ side };
	glm::ivec2 high{ 0 };
	for (int y = 0; y < side; ++y) {
		for (int x = 0; x < side; ++x) {
			const std::size_t pixel = (static_cast<std::size_t>(y) * side + x) * 4;
			const bool red = std::to_integer<int>(pixels[pixel]) > 200 && std::to_integer<int>(pixels[pixel + 1]) < 50;
			if (!red) continue;
			low = glm::min(low, glm::ivec2{ x, y });
			high = glm::max(high, glm::ivec2{ x + 1, y + 1 });
		}
	}
	BOOST_REQUIRE(high.x > low.x);
	BOOST_TEST(std::abs(static_cast<float>(high.x - low.x) - metrics.extent.x) <= 2.f);
	BOOST_TEST(std::abs(static_cast<float>(high.y - low.y) - metrics.extent.y) <= 2.f);
}

BOOST_AUTO_TEST_SUITE_END()
