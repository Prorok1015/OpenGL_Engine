#include <boost/test/unit_test.hpp>
#include "rnd_pipeline_call_fixture.hpp"
#include "rnd_test_fonts.hpp"
#include <snk/render/rnd_extractor_interface.h>
#include <snk/render/rnd_frame_assembler.h>
#include <snk/render/rnd_frame_context.h>
#include <snk/render/rnd_frame_stream.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/render/text/rnd_glyph_atlas_feeder.h>
#include <snk/render/text/rnd_glyph_rasterizer.h>
#include <snk/render/text/rnd_text_services.h>
#include <snk/resource/res_system.h>
#include <snk/scene/level/scn_display_fit.h>
#include <snk/scene/level/scn_world_display.h>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/scn_text.h>
#include <snk/scene/ui/scn_ui_layout.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <optional>
#include <stop_token>
#include <vector>

// US-68-H (#1657): the screen's text across player_scale. A screen display with display_fit sizes a HUD world, whose
// camera is orthographic in UI units. Null render backend, a fake rasterizer on a synchronous port.
namespace
{
	using test_util::pipeline_call_fixture;

	constexpr int k_room_layer = 0;
	constexpr int k_hud_layer = 5;
	constexpr int k_settle_frames = 12;
	constexpr float k_text_size = 37.f;
	// The cell the fake rasterizer gives has a field left of the letter, so the quad's edge is not the letter's.
	constexpr glm::ivec2 k_cell_size{ 20, 30 };
	constexpr glm::ivec2 k_cell_offset{ -4, 30 };
	// The test font's left bearing, 50 of its 1000 units per em.
	constexpr float k_bearing_em = 0.05f;
	// Of the rasterizer's bitmaps.
	constexpr float k_atlas_em_px = 48.f;

	// From a quad's left edge to its letter's, in the text's units.
	constexpr float k_letter_inset = k_bearing_em * k_text_size
		- static_cast<float>(k_cell_offset.x) * k_text_size / k_atlas_em_px;

	struct counting_rasterizer : rnd::glyph_rasterizer_interface
	{
		mutable int rasterized = 0;

		batch_result rasterize(std::span<const std::byte>, std::uint32_t,
			std::span<const rnd::glyph_request> requests, std::stop_token) const override
		{
			batch_result result;
			for (const rnd::glyph_request& request : requests) {
				rnd::glyph_raster raster;
				raster.request = request;
				raster.size = k_cell_size;
				raster.offset = k_cell_offset;
				raster.pixels.assign(static_cast<std::size_t>(k_cell_size.x) * k_cell_size.y, std::uint8_t{ 255 });
				result.rasters.push_back(std::move(raster));
				++rasterized;
			}
			return result;
		}
	};

	// What the HUD's view got in the last frame: whether it was drawn, and where the left edges of its letters lie, in pixels
	// of its viewport.
	struct hud_probe final : rnd::extractor_interface
	{
		bool drawn = false;
		std::vector<float> left_edges;

		void extract(rnd::frame_context& context) override
		{
			drawn = false;
			left_edges.clear();
			for (const rnd::render_packet_t& packet : context.data.require<std::pmr::vector<rnd::render_packet_t>>()) {
				if (packet.camera.render_priority != k_hud_layer) continue;
				drawn = true;
				const glm::mat4 view_projection = packet.camera.projection_matrix * packet.camera.view_matrix;
				for (const rnd::draw_call_t& draw : packet.transparent_draws) {
					if (draw.geometry != rnd::frame_stream_geometry) continue;
					const auto& stream = context.data.require<rnd::frame_stream>();
					for (std::uint32_t quad = 0; quad < draw.indices_count; quad += 6) {
						const rnd::stream_vertex& corner = stream.vertices()[stream.indices()[draw.ind_begin + quad]];
						const glm::vec3 letter = corner.position + glm::vec3(k_letter_inset, 0.f, 0.f);
						const glm::vec4 clip = view_projection * draw.transform * glm::vec4(letter, 1.f);
						left_edges.push_back((clip.x / clip.w + 1.f) * 0.5f * static_cast<float>(packet.camera.viewport.z));
					}
				}
			}
		}
	};

	bool on_whole_pixels(const std::vector<float>& edges)
	{
		return std::ranges::all_of(edges, [](float edge) { return std::abs(edge - std::round(edge)) < 0.01f; });
	}

	struct text_dpi_fixture
	{
		text_dpi_fixture()
		{
			auto& resources = fx.storage.require<res::resource_system>();
			resources.registrate_adapter<test_fonts::tfont_adapter>(test_fonts::tfont_adapter::INFO);
			text().set_glyph_rasterizer(rasterizer, [](rnd::glyph_atlas_feeder::batch_work work, rnd::glyph_atlas_feeder::batch_done done) {
				done(work(std::stop_token{}));
			});
			font = res::tag{ "memory://t/a.tfont" };
			fx.memory_files->files[font] = test_util::to_bytes("glyph 65 600\nglyph 66 700\n");
			fx.storage.require<rnd::frame_assembler>().add_extractor(probe);

			auto& room = fx.add_world("room");
			fx.add_camera(room, k_room_layer, { 0, 0, 640, 360 });
			hud = &fx.add_world("hud");
			auto& hud_camera = fx.add_camera(*hud, k_hud_layer, { 0, 0, 64, 64 }, res::tag(res::tag::memory, "__text_dpi_hud_rt"));
			hud_camera.projection = scn::camera_projection::ortho;
			auto& reg = hud->state();
			camera = reg.view<scn::camera_component>().front();
			reg.emplace<scn::camera_pipeline>(camera).rect = scn::ortho_rect{ 0.f, 100.f, 0.f, 100.f };
			reg.emplace<scn::ui_root>(reg.create());

			display_world = &room;
			display = room.state().create();
			scn::world_display shown;
			shown.world = "hud";
			shown.output = scn::display_output::screen;
			shown.anchors = scn::display_anchors{ { 0.f, 0.f }, { 0.5f, 0.5f } };
			room.state().emplace<scn::world_display>(display, std::move(shown));
			room.state().emplace<scn::display_fit>(display, scn::display_fit{ scn::display_fit_mode::resize, 1080.f, 1.f });
		}

		~text_dpi_fixture()
		{
			fx.storage.require<res::resource_system>().unregistrate_adapter(test_fonts::tfont_adapter::INFO);
		}

		rnd::text_services& text() { return fx.storage.require<rnd::text_services>(); }

		void spawn_text(bool pixel_snap = true)
		{
			auto& reg = hud->state();
			const entt::entity e = reg.create();
			scn::text_component component;
			component.text = "ABAB";
			component.font = font;
			component.size = k_text_size;
			component.pixel_snap = pixel_snap;
			reg.emplace<scn::text_component>(e, std::move(component));
			// A fraction of a pixel at every scale of the test.
			glm::mat4 at{ 1.f };
			at[3] = { 10.7f, -40.3f, -5.f, 1.f };
			reg.emplace<scn::world_transform>(e, scn::world_transform{ at });
		}

		void next_frame()
		{
			test_util::pump(fx.tasks);
			BOOST_REQUIRE_EQUAL(fx.run_frames(1), 1);
		}

		void settle()
		{
			for (int i = 0; i < k_settle_frames; ++i) next_frame();
		}

		void set_player_scale(float scale)
		{
			display_world->state().patch<scn::display_fit>(display, [scale](scn::display_fit& fit) { fit.player_scale = scale; });
		}

		pipeline_call_fixture fx;
		std::shared_ptr<counting_rasterizer> rasterizer = std::make_shared<counting_rasterizer>();
		std::shared_ptr<hud_probe> probe = std::make_shared<hud_probe>();
		scn::world_context* hud = nullptr;
		scn::world_context* display_world = nullptr;
		entt::entity camera = entt::null;
		entt::entity display = entt::null;
		res::tag font;
	};
}

BOOST_FIXTURE_TEST_SUITE(AppEngineNullBackendTextDpi, text_dpi_fixture)

BOOST_AUTO_TEST_CASE(APlayerScale_KeepsTheAtlas)
{
	spawn_text();
	settle();
	BOOST_REQUIRE_EQUAL(probe->left_edges.size(), 4u);
	const std::uint64_t generation = text().atlas().generation();
	const std::uint32_t pages = text().atlas().pages();
	const int rasterized = rasterizer->rasterized;
	BOOST_REQUIRE_EQUAL(rasterized, 2);

	for (const float scale : { 1.5f, 1.f }) {
		set_player_scale(scale);
		settle();
		BOOST_TEST(probe->left_edges.size() == 4u);
		BOOST_TEST(text().atlas().generation() == generation);
		BOOST_TEST(text().atlas().pages() == pages);
		BOOST_TEST(rasterizer->rasterized == rasterized);
	}
}

BOOST_AUTO_TEST_CASE(AResizedScreenText_StartsItsLettersOnWholePixels_AtEveryPlayerScale)
{
	spawn_text();
	for (const float scale : { 1.f, 1.5f }) {
		BOOST_TEST_CONTEXT("player_scale " << scale) {
			set_player_scale(scale);
			settle();
			BOOST_REQUIRE_EQUAL(probe->left_edges.size(), 4u);
			BOOST_TEST(on_whole_pixels(probe->left_edges));
		}
	}
}

BOOST_AUTO_TEST_CASE(WithoutPixelSnap_TheLettersStayBetweenPixels)
{
	spawn_text(false);
	settle();
	BOOST_REQUIRE_EQUAL(probe->left_edges.size(), 4u);
	BOOST_TEST(!on_whole_pixels(probe->left_edges));
}

BOOST_AUTO_TEST_CASE(AViewOnRequest_IsDrawnOnceWithNewQuads_WhenThePlayerScaleChanges)
{
	spawn_text();
	hud->state().get<scn::camera_pipeline>(camera).refresh = scn::camera_refresh::on_request;
	settle();
	next_frame();
	BOOST_REQUIRE(!probe->drawn);

	set_player_scale(1.5f);
	int draws = 0;
	std::vector<float> edges;
	for (int i = 0; i < k_settle_frames; ++i) {
		next_frame();
		if (probe->drawn) {
			++draws;
			edges = probe->left_edges;
		}
	}
	BOOST_TEST(draws == 1);
	BOOST_REQUIRE_EQUAL(edges.size(), 4u);
	BOOST_TEST(on_whole_pixels(edges));
}

BOOST_AUTO_TEST_SUITE_END()
