#include <boost/test/unit_test.hpp>
#include "rnd_pipeline_call_fixture.hpp"
#include "rnd_test_fonts.hpp"
#include <snk/render/rnd_frame_context.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/render/text/rnd_glyph_atlas_feeder.h>
#include <snk/render/text/rnd_glyph_rasterizer.h>
#include <snk/render/text/rnd_text_services.h>
#include <snk/scene/scn_text.h>
#include <snk/resource/res_system.h>
#include <snk/render/shader/rnd_shader_object_params.h>
#include <snk/render/rnd_shader_problem.h>
#include <snk/render/rnd_render_pass_interface.h>
#include <snk/render/rnd_render_system.h>
#include <snk/render/rnd_material_instance_cache.h>
#include <snk/render/rnd_frame_stream.h>
#include <snk/render/rnd_frame_assembler.h>
#include <snk/render/rnd_extractor_interface.h>
#include <snk/render/rnd_compiled_pipeline.h>

#include <algorithm>
#include <memory>
#include <stop_token>
#include <vector>

// US-68-G (#1656): the draws the extractor makes for a world's texts. Null render backend, fonts from ".tfont" files,
// an 8x8 fake rasterizer on a synchronous port.
namespace {

using test_util::pipeline_call_fixture;

struct square_rasterizer : rnd::glyph_rasterizer_interface
{
	batch_result rasterize(std::span<const std::byte>, std::uint32_t,
		std::span<const rnd::glyph_request> requests, std::stop_token) const override
	{
		batch_result result;
		for (const rnd::glyph_request& request : requests) {
			rnd::glyph_raster raster;
			raster.request = request;
			raster.size = { 8, 8 };
			raster.pixels.assign(64, std::uint8_t{ 255 });
			result.rasters.push_back(std::move(raster));
		}
		return result;
	}
};

struct seen_packet
{
	std::vector<rnd::draw_call_t> opaque;
	std::vector<rnd::draw_call_t> transparent;
	std::vector<rnd::per_draw_params> per_draw;

	static bool of_text(const rnd::draw_call_t& draw) { return draw.geometry == rnd::frame_stream_geometry; }
	std::vector<rnd::draw_call_t> texts(const std::vector<rnd::draw_call_t>& draws) const
	{
		std::vector<rnd::draw_call_t> out;
		std::ranges::copy_if(draws, std::back_inserter(out), of_text);
		return out;
	}
};

// Runs after the scene's extractor and copies what the packets hold.
struct packet_probe final : rnd::extractor_interface
{
	std::vector<seen_packet> packets;

	void extract(rnd::frame_context& context) override
	{
		packets.clear();
		for (const rnd::render_packet_t& packet : context.data.require<std::pmr::vector<rnd::render_packet_t>>()) {
			seen_packet seen;
			seen.opaque.assign(packet.opaque_draws.begin(), packet.opaque_draws.end());
			seen.transparent.assign(packet.transparent_draws.begin(), packet.transparent_draws.end());
			seen.per_draw.assign(packet.per_draw.begin(), packet.per_draw.end());
			packets.push_back(std::move(seen));
		}
	}
};

struct text_draw_fixture
{
	text_draw_fixture()
	{
		auto& resources = fx.storage.require<res::resource_system>();
		resources.registrate_adapter<test_fonts::tfont_adapter>(test_fonts::tfont_adapter::INFO);
		text().set_glyph_rasterizer(std::make_shared<square_rasterizer>(),
			[](rnd::glyph_atlas_feeder::batch_work work, rnd::glyph_atlas_feeder::batch_done done) {
				done(work(std::stop_token{}));
			});
		font = res::tag{ "memory://t/a.tfont" };
		fx.memory_files->files[font] = test_util::to_bytes("glyph 65 600\nglyph 66 700\n");
		world = &fx.add_world("text");
		fx.storage.require<rnd::frame_assembler>().add_extractor(probe);
	}

	~text_draw_fixture()
	{
		fx.storage.require<res::resource_system>().unregistrate_adapter(test_fonts::tfont_adapter::INFO);
	}

	rnd::text_services& text() { return fx.storage.require<rnd::text_services>(); }

	entt::entity spawn(std::string value, scn::text_render_mode mode = scn::text_render_mode::blend, float size = 1.f)
	{
		auto& reg = world->state();
		const entt::entity e = reg.create();
		scn::text_component component;
		component.text = std::move(value);
		component.font = font;
		component.size = size;
		component.render_mode = mode;
		reg.emplace<scn::text_component>(e, std::move(component));
		glm::mat4 at{ 1.f };
		at[3] = { 0.f, 0.f, -5.f, 1.f };
		reg.emplace<scn::world_transform>(e, scn::world_transform{ at });
		return e;
	}

	// The fonts, the glyphs and the text materials load over the first frames.
	const std::vector<seen_packet>& settled(int frames = 6)
	{
		for (int i = 0; i < frames; ++i) fx.capture_frame();
		return probe->packets;
	}

	pipeline_call_fixture fx;
	std::shared_ptr<packet_probe> probe = std::make_shared<packet_probe>();
	scn::world_context* world = nullptr;
	res::tag font;
};

constexpr glm::ivec4 k_view{ 0, 0, 640, 480 };
const res::tag k_box_geom = res::tag::make("shapes/box.geom.desc");
constexpr std::size_t k_box_vertices = 24;
constexpr std::size_t k_box_indices = 36;

rnd::compiled_pipeline default_pipeline_with_mode(pipeline_call_fixture& fx, std::string_view mode)
{
	auto& rs = fx.storage.require<res::resource_system>();
	const auto handle = rs.require_sync<rnd::pipeline_desc>(rs.engine_file("pipelines/default.pipeline.desc"));
	BOOST_REQUIRE(handle.get_sync());
	rnd::compiled_pipeline pipeline = rnd::compile_pipeline(rs, fx.storage.require<desc::desc_system>(), handle);
	BOOST_REQUIRE(pipeline.ok());
	const auto prepass = std::ranges::find(pipeline.passes, "prepass", &rnd::compiled_pipeline_pass::name);
	BOOST_REQUIRE(prepass != pipeline.passes.end());
	BOOST_REQUIRE(prepass->pass.shader.has_value());
	prepass->pass.shader->shader_pass = std::string{ mode };
	return pipeline;
}

}

BOOST_FIXTURE_TEST_SUITE(AppEngineNullBackendTextDraw, text_draw_fixture)

BOOST_AUTO_TEST_CASE(ABlendText_IsATransparentDrawOfTheStream_WithItsAtlasPage)
{
	fx.add_camera(*world, 0, k_view);
	spawn("AB");
	const auto& packets = settled();
	BOOST_REQUIRE_EQUAL(packets.size(), 1u);
	const auto draws = packets[0].texts(packets[0].transparent);
	BOOST_REQUIRE_EQUAL(draws.size(), 1u);
	BOOST_TEST(packets[0].texts(packets[0].opaque).empty());
	BOOST_TEST(draws[0].indices_count == 12u);
	BOOST_TEST(draws[0].vx_begin == 0u);
	BOOST_REQUIRE(draws[0].per_draw.is_valid());
	const rnd::per_draw_params& own = packets[0].per_draw[draws[0].per_draw.index];
	BOOST_CHECK(own.texture == text().page_texture(0));
	BOOST_TEST(own.texture.is_valid());
}

BOOST_AUTO_TEST_CASE(ACutoutText_IsAnOpaqueDraw)
{
	fx.add_camera(*world, 0, k_view);
	spawn("A", scn::text_render_mode::cutout);
	const auto& packets = settled();
	BOOST_REQUIRE_EQUAL(packets.size(), 1u);
	BOOST_TEST(packets[0].texts(packets[0].opaque).size() == 1u);
	BOOST_TEST(packets[0].texts(packets[0].transparent).empty());
}

BOOST_AUTO_TEST_CASE(TwoCamerasOfAWorld_DrawTheSameRanges)
{
	fx.add_camera(*world, 0, k_view);
	fx.add_camera(*world, 1, k_view);
	spawn("AB");
	const auto& packets = settled();
	BOOST_REQUIRE_EQUAL(packets.size(), 2u);
	const auto first = packets[0].texts(packets[0].transparent);
	const auto second = packets[1].texts(packets[1].transparent);
	BOOST_REQUIRE_EQUAL(first.size(), 1u);
	BOOST_REQUIRE_EQUAL(second.size(), 1u);
	BOOST_TEST(first[0].ind_begin == second[0].ind_begin);
	BOOST_TEST(first[0].indices_count == second[0].indices_count);
}

BOOST_AUTO_TEST_CASE(EmptyBlankAndTooSmallTexts_AreNotDrawn)
{
	fx.add_camera(*world, 0, k_view);
	spawn("");
	spawn("   ");
	spawn("A", scn::text_render_mode::blend, 0.001f);
	const auto& packets = settled();
	BOOST_REQUIRE_EQUAL(packets.size(), 1u);
	BOOST_TEST(packets[0].texts(packets[0].transparent).empty());
}

BOOST_AUTO_TEST_CASE(ANodesTextGoesAfterItsMesh_UnderASortByHierarchy)
{
	fx.add_camera(*world, 0, k_view);
	const auto material = fx.make_material("panel", scn::pass_queue::OPAQUE, "shaders/scene.shader.desc");
	const entt::entity node = fx.add_mesh(*world, "panel", k_box_geom, k_box_vertices,
		k_box_indices, material, { 0.f, 0.f, -6.f });
	auto& reg = world->state();
	scn::text_component label;
	label.text = "A";
	label.font = font;
	label.render_mode = scn::text_render_mode::cutout;
	reg.emplace<scn::text_component>(node, std::move(label));
	const entt::entity root = reg.create();
	reg.emplace<scn::world_root_component>(root);
	reg.emplace<scn::parent_component>(node, scn::parent_component{ root });
	reg.emplace<scn::children_component>(root, scn::children_component{ { node } });

	rnd::compiled_pipeline pipeline = default_pipeline_with_mode(fx, "depth_only");
	const auto screen = std::ranges::find(pipeline.passes, "opaque_screen", &rnd::compiled_pipeline_pass::name);
	BOOST_REQUIRE(screen != pipeline.passes.end());
	BOOST_REQUIRE(screen->pass.filter.has_value());
	screen->pass.filter->sort = rnd::pass_sort_mode::hierarchy;
	BOOST_TEST(fx.storage.require<rnd::render_system>().set_pipeline(pipeline).empty());

	const auto& packets = settled();
	BOOST_REQUIRE_EQUAL(packets.size(), 1u);
	const auto labels = packets[0].texts(packets[0].opaque);
	BOOST_REQUIRE_EQUAL(labels.size(), 1u);
	BOOST_TEST(labels[0].hierarchy_order == rnd::hierarchy_place::per_node + rnd::hierarchy_place::text);
	const auto mesh = std::ranges::find_if(packets[0].opaque,
		[](const rnd::draw_call_t& draw) { return !seen_packet::of_text(draw); });
	BOOST_REQUIRE(mesh != packets[0].opaque.end());
	BOOST_TEST(mesh->hierarchy_order == rnd::hierarchy_place::per_node + rnd::hierarchy_place::mesh);
}

BOOST_AUTO_TEST_SUITE_END()
