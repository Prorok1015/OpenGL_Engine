#include <boost/test/unit_test.hpp>
#include "rnd_pipeline_call_fixture.hpp"
#include "rnd_test_fonts.hpp"
#include "ui_image_scene.hpp"
#include <snk/render/rnd_frame_context.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/render/text/rnd_glyph_atlas_feeder.h>
#include <snk/render/text/rnd_glyph_rasterizer.h>
#include <snk/render/text/rnd_text_frame.h>
#include <snk/render/text/rnd_text_services.h>
#include <snk/render/text/rnd_text_effects.h>
#include <snk/scene/level/scn_view_problems.h>
#include <snk/scene/scn_text.h>
#include <snk/scene/scn_text_effects.h>
#include <snk/scene/ui/scn_ui_state.h>
#include <snk/scene/ui/scn_ui_style.h>
#include <snk/config/cfg_variables.h>
#include <snk/render/shader/rnd_shader_config_cache.h>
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
#include <optional>
#include <stop_token>
#include <vector>

// US-68-G (#1656): the draws the extractor makes for a world's texts. Null render backend, fonts from ".tfont" files,
// an 8x8 fake rasterizer on a synchronous port.
namespace {

using test_util::pipeline_call_fixture;

struct square_rasterizer : rnd::glyph_rasterizer_interface
{
	explicit square_rasterizer(int side = 8) : side(side) {}
	int side;

	batch_result rasterize(std::span<const std::byte>, std::uint32_t,
		std::span<const rnd::glyph_request> requests, std::stop_token) const override
	{
		batch_result result;
		for (const rnd::glyph_request& request : requests) {
			rnd::glyph_raster raster;
			raster.request = request;
			raster.size = { side, side };
			raster.pixels.assign(static_cast<std::size_t>(side) * side, std::uint8_t{ 255 });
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
	std::vector<rnd::object_params> params;

	// What each of the texts' draws draws, in the packet's order.
	std::vector<rnd::text_layer> layers(const std::vector<rnd::draw_call_t>& draws) const
	{
		std::vector<rnd::text_layer> out;
		for (const rnd::draw_call_t& draw : texts(draws)) {
			out.push_back(draw.params.is_valid() ? static_cast<rnd::text_layer>(static_cast<int>(params.at(draw.params.index).values[3].w))
				: rnd::text_layer::letters);
		}
		return out;
	}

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
			seen.params.assign(packet.params.begin(), packet.params.end());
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

	void rasterize_at(int side)
	{
		text().set_glyph_rasterizer(std::make_shared<square_rasterizer>(side),
			[](rnd::glyph_atlas_feeder::batch_work work, rnd::glyph_atlas_feeder::batch_done done) {
				done(work(std::stop_token{}));
			});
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

const test_util::recorded_pass& pass_named(const test_util::recorded_frame& frame, std::string_view name)
{
	const auto pass = std::ranges::find(frame.passes, name, &test_util::recorded_pass::name);
	BOOST_REQUIRE(pass != frame.passes.end());
	return *pass;
}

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

// Sets fonts/text_min_px for the engines made while it lives.
struct text_min_px_guard
{
	explicit text_min_px_guard(int pixels) { cfg::set_variable("fonts/text_min_px", std::to_string(pixels)); }
	~text_min_px_guard() { cfg::set_variable("fonts/text_min_px", "8"); }
	text_min_px_guard(const text_min_px_guard&) = delete;
	text_min_px_guard& operator=(const text_min_px_guard&) = delete;
};

struct large_min_px_fixture : text_min_px_guard, text_draw_fixture
{
	large_min_px_fixture() : text_min_px_guard(10000) {}
};

BOOST_AUTO_TEST_SUITE(AppEngineNullBackendTextDrawConfig)

BOOST_FIXTURE_TEST_CASE(TheSmallestSize_IsTheCfgKey, large_min_px_fixture)
{
	fx.add_camera(*world, 0, k_view);
	spawn("A");
	const auto& packets = settled();
	BOOST_REQUIRE_EQUAL(packets.size(), 1u);
	BOOST_TEST(packets[0].texts(packets[0].transparent).empty());
}

BOOST_FIXTURE_TEST_CASE(AnOrthographicView_DrawsATextBelowTheSmallestSize, large_min_px_fixture)
{
	fx.add_camera(*world, 0, k_view);
	auto& ortho = fx.add_camera(*world, 1, k_view);
	ortho.projection = scn::camera_projection::ortho;
	ortho.ortho_size = 10.f;
	spawn("A");
	const auto& packets = settled();
	BOOST_REQUIRE_EQUAL(packets.size(), 2u);
	BOOST_TEST(packets[0].texts(packets[0].transparent).empty());
	BOOST_TEST(packets[1].texts(packets[1].transparent).size() == 1u);
}

BOOST_AUTO_TEST_SUITE_END()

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

BOOST_AUTO_TEST_CASE(EmptyBlankAndTooSmallTexts_AreNotDrawn_AnOrdinaryOneIs)
{
	fx.add_camera(*world, 0, k_view);
	spawn("A");
	spawn("");
	spawn("   ");
	spawn("A", scn::text_render_mode::blend, 0.001f);
	const auto& packets = settled();
	BOOST_REQUIRE_EQUAL(packets.size(), 1u);
	BOOST_TEST(packets[0].texts(packets[0].transparent).size() == 1u);
}

// The same text is above the limit in one view and below it in a small one.
BOOST_AUTO_TEST_CASE(TheSmallestSize_IsJudgedInEachView)
{
	fx.add_camera(*world, 0, k_view);
	fx.add_camera(*world, 1, { 0, 0, 16, 16 });
	spawn("A");
	const auto& packets = settled();
	BOOST_REQUIRE_EQUAL(packets.size(), 2u);
	BOOST_TEST(packets[0].texts(packets[0].transparent).size() == 1u);
	BOOST_TEST(packets[1].texts(packets[1].transparent).empty());
}

BOOST_AUTO_TEST_CASE(AnOrthographicCamera_HasSnappedQuadsOfItsOwn)
{
	fx.add_camera(*world, 0, k_view);
	auto& ortho = fx.add_camera(*world, 1, k_view);
	ortho.projection = scn::camera_projection::ortho;
	ortho.ortho_size = 10.f;
	spawn("AB");
	const auto& packets = settled();
	BOOST_REQUIRE_EQUAL(packets.size(), 2u);
	const auto seen_in_perspective = packets[0].texts(packets[0].transparent);
	const auto snapped = packets[1].texts(packets[1].transparent);
	BOOST_REQUIRE_EQUAL(seen_in_perspective.size(), 1u);
	BOOST_REQUIRE_EQUAL(snapped.size(), 1u);
	BOOST_TEST(seen_in_perspective[0].ind_begin != snapped[0].ind_begin);
}

BOOST_AUTO_TEST_CASE(ATextOnTwoAtlasPages_IsTwoDraws)
{
	rasterize_at(1500);	// one glyph fills a 2048 px atlas page
	fx.add_camera(*world, 0, k_view);
	spawn("ABAB");
	const auto& packets = settled();
	BOOST_REQUIRE_EQUAL(packets.size(), 1u);
	const auto draws = packets[0].texts(packets[0].transparent);
	BOOST_REQUIRE_EQUAL(draws.size(), 2u);
	BOOST_TEST(draws[0].indices_count + draws[1].indices_count == 24u);
}

BOOST_AUTO_TEST_CASE(ACutoutText_IsInTheDepthPrepass_ABlendOneIsNot)
{
	fx.add_camera(*world, 0, k_view);
	spawn("A", scn::text_render_mode::cutout);
	spawn("AB");
	settled();
	const test_util::recorded_frame frame = fx.capture_frame();
	const auto& prepass = pass_named(frame, "prepass").draws;
	BOOST_REQUIRE_EQUAL(prepass.size(), 1u);
	BOOST_TEST(prepass[0].index_count == 6u);
}

// The material compiler gives both materials ALPHA_TEST; the branch is told by TEXT_CUTOUT, in every mode.
BOOST_AUTO_TEST_CASE(OnlyTheCutoutMaterial_IsBuiltWithTextCutout_InEveryMode)
{
	auto& render = fx.storage.require<rnd::render_system>();
	rnd::shader_config_cache variants;
	rnd::material_instance_cache cache(variants, render.get_texture_manager());
	cache.set_pass_modes({ { "depth_only", {} }, { "ui", {} } });
	for (const rnd::text_render_mode mode : { rnd::text_render_mode::blend, rnd::text_render_mode::cutout }) {
		const bool cutout = mode == rnd::text_render_mode::cutout;
		BOOST_TEST_CONTEXT((cutout ? "cutout" : "blend")) {
			for (int i = 0; i < 4 && !text().text_material(mode); ++i) fx.capture_frame();
			const auto desc = text().text_material(mode);
			BOOST_REQUIRE(desc);
			for (int i = 0; i < 4; ++i) fx.capture_frame();
			cache.begin_frame(render.get_material_compiler());
			const auto id = cache.acquire(desc, false, false);
			const auto has_cutout = [&](rnd::variant_id variant) {
				const auto& defines = variants.resolve(variant).defines;
				return std::ranges::find(defines, "TEXT_CUTOUT") != defines.end();
			};
			BOOST_TEST(has_cutout(cache.get(id).base) == cutout);
			BOOST_TEST(has_cutout(cache.get(id).opaque) == cutout);
			const auto ui = cache.pass_mode_index("ui");
			BOOST_REQUIRE(ui.has_value());
			BOOST_REQUIRE(cache.pass_mode_variant(id, *ui, false).is_valid());
			BOOST_TEST(has_cutout(cache.pass_mode_variant(id, *ui, false)) == cutout);
		}
	}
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

// #1636: the container cuts a text as it cuts a panel, in the pixels of each view.
BOOST_AUTO_TEST_CASE(ATextUnderAContainer_IsCutLikeItsPanel_InEachView)
{
	const auto add_view = [&](int layer, glm::vec2 from) {
		auto& cam = fx.add_camera(*world, layer, { 0, 0, 200, 100 });
		cam.projection = scn::camera_projection::ortho;
		cam.ortho_size = 100.f;
		auto& reg = world->state();
		reg.get<scn::world_transform>(entt::to_entity(reg.storage<scn::camera_component>(), cam)).world =
			glm::translate(glm::mat4{ 1.f }, glm::vec3{ from.x + 100.f, -(from.y + 50.f), 1.f });
	};
	add_view(0, {});
	add_view(1, { 10.f, 5.f });
	auto& reg = world->state();
	test_util::ui_elements ui(reg);
	const auto add_label = [&](std::optional<scn::ui_clip_rect> clip) {
		const entt::entity e = ui.add({ 20.f, 0.f, 120.f, 40.f }, {}, clip);
		scn::text_component label;
		label.text = "A";
		label.font = font;
		label.size = 30.f;
		reg.emplace<scn::text_component>(e, std::move(label));
		return e;
	};
	const entt::entity cut = add_label(scn::ui_clip_rect{ { 20.f, 10.f }, { 80.f, 40.f } });

	const std::vector<glm::ivec4> expected{ { 20, 60, 60, 30 }, { 10, 65, 60, 30 } };
	settled();
	BOOST_REQUIRE_EQUAL(probe->packets.size(), 2u);
	for (std::size_t view = 0; view < expected.size(); ++view) {
		const seen_packet& packet = probe->packets[view];
		BOOST_REQUIRE_EQUAL(packet.transparent.size(), 2u);
		BOOST_REQUIRE_EQUAL(packet.texts(packet.transparent).size(), 1u);
		for (const rnd::draw_call_t& draw : packet.transparent) {
			const rnd::per_draw_params& own = packet.per_draw.at(draw.per_draw.index);
			BOOST_TEST(own.clipped == 1u);
			BOOST_TEST((own.clip_rect == expected[view]));
		}
	}

	reg.replace<scn::ui_clip_rect>(cut, scn::ui_clip_rect{ { 20.f, 40.f }, { 80.f, 40.f } });
	settled(1);
	BOOST_TEST(probe->packets.at(0).transparent.empty());

	reg.remove<scn::ui_clip_rect>(cut);
	settled(1);
	const auto whole = probe->packets.at(0).texts(probe->packets.at(0).transparent);
	BOOST_REQUIRE_EQUAL(whole.size(), 1u);
	BOOST_TEST(probe->packets.at(0).per_draw.at(whole.front().per_draw.index).clipped == 0u);
}

// Under the ui mode, in one pass: whatever the queues and the materials.
BOOST_AUTO_TEST_CASE(ANodesMeshImageAndText_AreDrawnInThatOrder_UnderASortByHierarchy)
{
	test_util::use_ui_pipeline(fx.storage);
	fx.add_camera(*world, 0, k_view);
	auto& reg = world->state();
	test_util::ui_elements ui(reg);
	const auto material = fx.make_material("under_a_text", scn::pass_queue::TRANSPARENT, "shaders/ui_image.shader.desc");
	const auto add_node = [&](scn::text_render_mode mode) {
		const entt::entity node = ui.add({ 0.f, 0.f, 10.f, 10.f }, {});
		glm::mat4 at{ 1.f };
		at[3] = { 0.f, 0.f, -5.f, 1.f };
		reg.emplace<scn::world_transform>(node, scn::world_transform{ at });
		reg.emplace<scn::name_component>(node, scn::name_component{ "node" });
		reg.emplace<scn::renderable>(node);
		reg.emplace<scn::geometry_component>(node, scn::geometry_component{ k_box_geom });
		reg.emplace<scn::mesh_component>(node, scn::mesh_component{ scn::mesh_view{ 0, k_box_vertices, 0, k_box_indices } });
		reg.emplace<scn::material_desc_component>(node, scn::material_desc_component{ material, true });
		scn::text_component label;
		label.text = "A";
		label.font = font;
		label.render_mode = mode;
		reg.emplace<scn::text_component>(node, std::move(label));
	};
	add_node(scn::text_render_mode::blend);
	add_node(scn::text_render_mode::cutout);

	settled();
	const test_util::recorded_frame frame = fx.capture_frame();
	std::vector<unsigned int> drawn;
	for (const test_util::recorded_draw& draw : pass_named(frame, "ui").draws) {
		drawn.push_back(draw.index_count);
	}
	constexpr unsigned int nine_slice = 54;
	constexpr unsigned int glyph = 6;
	const std::vector<unsigned int> expected{ k_box_indices, nine_slice, glyph, k_box_indices, nine_slice, glyph };
	BOOST_TEST(drawn == expected, boost::test_tools::per_element());
}

// #1660: outline, glow and shadow.
constexpr scn::text_effects k_all_effects{ .outline_width = 0.05f, .glow_radius = 0.05f, .shadow_offset = { 0.05f, 0.05f } };
using layer = rnd::text_layer;

BOOST_AUTO_TEST_CASE(TheEffectsOfAText_AreWholeLayersUnderItsLetters_InAUiView)
{
	test_util::use_ui_pipeline(fx.storage);
	fx.add_camera(*world, 0, k_view);
	rasterize_at(1500);	// one glyph fills a 2048 px atlas page
	world->state().emplace<scn::text_effects>(spawn("AB"), k_all_effects);
	const auto& packets = settled();
	BOOST_REQUIRE_EQUAL(packets.size(), 1u);
	const std::vector<layer> expected{ layer::shadow, layer::shadow, layer::glow, layer::glow, layer::outline, layer::outline,
		layer::letters, layer::letters };
	BOOST_TEST((packets[0].layers(packets[0].transparent) == expected));
	const auto draws = packets[0].texts(packets[0].transparent);
	BOOST_REQUIRE_EQUAL(draws.size(), expected.size());
	for (std::size_t i = 0; i < draws.size(); ++i) {
		BOOST_TEST(draws[i].ind_begin == draws[i % 2].ind_begin);
		BOOST_TEST(draws[i].hierarchy_order == draws[0].hierarchy_order);
		const rnd::per_draw_params& own = packets[0].per_draw.at(draws[i].per_draw.index);
		BOOST_CHECK(own.texture == packets[0].per_draw.at(draws[i % 2].per_draw.index).texture);
		BOOST_TEST((own.slice == glm::vec4{ 0.f }) == (expected[i] == layer::letters));
	}
}

BOOST_AUTO_TEST_CASE(TheEffectsOfABlendText_AreOneDraw_InAViewWithoutAnOrder)
{
	fx.add_camera(*world, 0, k_view);
	world->state().emplace<scn::text_effects>(spawn("AB"), k_all_effects);
	const auto& packets = settled();
	BOOST_REQUIRE_EQUAL(packets.size(), 1u);
	BOOST_TEST((packets[0].layers(packets[0].transparent) == std::vector<layer>{ layer::all }));
}

BOOST_AUTO_TEST_CASE(TheEffectsOfACutoutText_AreLayers_InThePrepassToo_WithoutAGlow)
{
	fx.add_camera(*world, 0, k_view);
	world->state().emplace<scn::text_effects>(spawn("AB", scn::text_render_mode::cutout), k_all_effects);
	const auto& packets = settled();
	BOOST_REQUIRE_EQUAL(packets.size(), 1u);
	const std::vector<layer> expected{ layer::shadow, layer::outline, layer::letters };
	BOOST_TEST((packets[0].layers(packets[0].opaque) == expected));
	BOOST_TEST(pass_named(fx.capture_frame(), "prepass").draws.size() == expected.size());
}

BOOST_AUTO_TEST_CASE(EffectsThatShowNothing_LeaveTheDrawOfThePlainText)
{
	test_util::use_ui_pipeline(fx.storage);
	fx.add_camera(*world, 0, k_view);
	const entt::entity text = spawn("AB");
	scn::text_effects unseen = k_all_effects;
	unseen.outline_color.a = unseen.glow_color.a = unseen.shadow_color.a = 0.f;
	for (const scn::text_effects& effects : { scn::text_effects{}, unseen }) {
		world->state().emplace_or_replace<scn::text_effects>(text, effects);
		const auto& packets = settled();
		BOOST_REQUIRE_EQUAL(packets.size(), 1u);
		const auto draws = packets[0].texts(packets[0].transparent);
		BOOST_REQUIRE_EQUAL(draws.size(), 1u);
		BOOST_TEST(!draws[0].params.is_valid());
		BOOST_TEST((packets[0].per_draw.at(draws[0].per_draw.index).slice == glm::vec4{ 0.f }));
	}
}

// #1786: a look of the state gives the text its colour, and with it the opacity of the effects.
BOOST_AUTO_TEST_CASE(TheEffectsOfAStyledText_FadeWithTheColourOfItsState)
{
	fx.add_camera(*world, 0, k_view);
	auto& reg = world->state();
	const entt::entity button = spawn("A");
	reg.emplace<scn::ui_capture>(button);
	reg.emplace<scn::text_effects>(button, k_all_effects);
	scn::ui_style style;
	style.hovered = scn::ui_state_look{ .color = glm::vec4{ 1.f, 1.f, 1.f, 0.25f }, .texture = {}, .uv_rect = {} };
	reg.emplace<scn::ui_style>(button, style);
	const auto outline_alpha = [&] {
		const seen_packet& packet = probe->packets.at(0);
		const auto draws = packet.texts(packet.transparent);
		BOOST_REQUIRE_EQUAL(draws.size(), 1u);
		return packet.params.at(draws[0].params.index).values[0].a;
	};
	settled();
	BOOST_TEST(outline_alpha() == 1.f);

	reg.emplace<scn::ui_state>(button, scn::ui_state{ static_cast<std::uint8_t>(scn::ui_state_flag::hovered) });
	settled(1);
	BOOST_TEST(outline_alpha() == 0.25f);
}

BOOST_AUTO_TEST_CASE(EffectsThatAreCut_GiveARow_UntilTheyFit)
{
	fx.add_camera(*world, 0, k_view);
	auto& reg = world->state();
	const entt::entity text = spawn("A");
	reg.emplace<scn::name_component>(text, scn::name_component{ "title" });
	reg.emplace<scn::text_effects>(text, scn::text_effects{ .shadow_offset = { 0.5f, 0.f } });
	settled(1);
	const auto* problems = reg.ctx().find<scn::view_problems>();
	BOOST_REQUIRE(problems);
	BOOST_REQUIRE_EQUAL(problems->rows.size(), 1u);
	BOOST_TEST(problems->rows[0].find("'title'") != std::string::npos, problems->rows[0]);
	BOOST_TEST(problems->rows[0].find("shadow_offset") != std::string::npos, problems->rows[0]);

	reg.replace<scn::text_effects>(text, k_all_effects);
	settled(1);
	BOOST_TEST(problems->rows.empty());
}

// #1786: the label of a button follows the button; the text itself is not written.
BOOST_AUTO_TEST_CASE(AStyledText_TakesTheColourOfTheStateOfItsElement)
{
	struct color_probe final : rnd::extractor_interface
	{
		std::vector<glm::vec4> colors;
		void extract(rnd::frame_context& context) override
		{
			colors.clear();
			for (const rnd::text_run& run : context.data.require<rnd::text_frame>().runs) colors.push_back(run.color);
		}
	};
	const auto colors = std::make_shared<color_probe>();
	fx.storage.require<rnd::frame_assembler>().add_extractor(colors);
	auto& cam = fx.add_camera(*world, 0, { 0, 0, 200, 100 });
	cam.projection = scn::camera_projection::ortho;
	cam.ortho_size = 100.f;
	auto& reg = world->state();
	test_util::ui_elements ui(reg);
	const entt::entity button = ui.add({ 0.f, 0.f, 100.f, 40.f }, {});
	reg.emplace<scn::ui_capture>(button);
	const entt::entity node = ui.add({ 0.f, 0.f, 100.f, 40.f }, {}, {}, button);
	reg.emplace<scn::parent_component>(node, button);
	scn::text_component label;
	label.text = "A";
	label.font = font;
	label.size = 30.f;
	reg.emplace<scn::text_component>(node, std::move(label));
	const glm::vec4 hover{ 1.f, 0.f, 0.f, 1.f };
	scn::ui_style style;
	style.hovered = scn::ui_state_look{ .color = hover, .texture = {}, .uv_rect = {} };
	reg.emplace<scn::ui_style>(node, style);
	settled();
	BOOST_TEST((colors->colors == std::vector{ glm::vec4{ 1.f } }));

	reg.emplace<scn::ui_state>(button, scn::ui_state{ static_cast<std::uint8_t>(scn::ui_state_flag::hovered) });
	settled(1);
	BOOST_TEST((colors->colors == std::vector{ hover }));
	BOOST_TEST((reg.get<scn::text_component>(node).color == glm::vec4{ 1.f }));
}

BOOST_AUTO_TEST_SUITE_END()
