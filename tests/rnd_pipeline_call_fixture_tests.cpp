#include <boost/test/unit_test.hpp>
#include "rnd_pipeline_call_fixture.hpp"
#include "sky_scene.hpp"
#include "pipeline/rnd_view_rect.h"
#include <snk/common/logger/engine_log_sinks.h>
#include <snk/render/rnd_compiled_pipeline.h>
#include <snk/render/rnd_extractor_interface.h>
#include <snk/render/rnd_frame_assembler.h>
#include <snk/render/rnd_frame_stream.h>
#include <snk/render/rnd_pipeline_pass.h>
#include <snk/render/rnd_pipeline_pass_registry.h>
#include <snk/render/rnd_material_instance_cache.h>
#include <snk/render/rnd_render_system.h>
#include <snk/render/rnd_render_pass_interface.h>
#include <snk/render/rnd_shader_problem.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/render/shader/rnd_shader_object_params.h>
#include <snk/resource/res_system.h>
#include <snk/scene/level/scn_view_problems.h>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/scn_debug_draw.h>
#include <snk/scene/scn_local_lights.h>
#include <snk/scene/scn_material_params_override.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_spatial.h>
#include <snk/scene/scn_timeline_binding.h>
#include <snk/scene/scn_timeline_desc.h>
#include <memory>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

// Records and asserts the exact driver call sequence of render_frame (EPIC-85 section 7, #1620): frame_upload (set-calls
// only), then the default pipeline's passes, named as it names them: prepass, opaque, sky, transparent (WBOIT), compose, debug.
// Each frame is compared whole with its golden in tests/data/pipeline_golden, recorded on the old passes; step 2 (#1621) draws view by view and changed the two scenes with two views, #566 put the debug pass after compose.

namespace
{
	using namespace test_util;
	namespace drv = rnd::driver;

	// No offset: AnOffsetScreenCamera has its own scene (#1688).
	constexpr glm::ivec4 k_vp{ 0, 0, 320, 200 };
	constexpr glm::ivec2 k_vp_size{ 320, 200 };

	const res::tag k_box_geom = res::tag::make("shapes/box.geom.desc");
	constexpr std::size_t k_box_vertices = 24;
	constexpr std::size_t k_box_indices = 36;

	struct scene_parts
	{
		bool transparent_and_mix = true;
		bool sky = true;
		bool debug_lines = true;
	};

	constexpr scene_parts k_no_transparent{ false, true, true };
	constexpr scene_parts k_no_sky{ true, false, true };
	constexpr scene_parts k_no_debug_lines{ true, true, false };

	// Populates `world` with opaque and, per `parts`, transparent + MIX, skybox and skeleton debug lines.
	void populate_full_scene(pipeline_call_fixture& fx, scn::world_context& world, const scene_parts& parts = {})
	{
		auto opaque_mat = fx.make_material("opaque", scn::pass_queue::OPAQUE, "shaders/scene.shader.desc");
		fx.add_mesh(world, "opaque_box", k_box_geom, k_box_vertices, k_box_indices, opaque_mat, { 0.f, 0.f, -6.f }, 0, 0);

		if (parts.transparent_and_mix) {
			auto trans_mat = fx.make_material("trans", scn::pass_queue::TRANSPARENT, "shaders/mix_opaque_trans_scene.shader.desc");
			auto mix_mat = fx.make_material("mix", scn::pass_queue::MIX, "shaders/mix_opaque_trans_scene.shader.desc");
			// Sub-range offsets on mix_box verify base_vertex / base_index forwarding too.
			fx.add_mesh(world, "trans_box", k_box_geom, k_box_vertices, 18, trans_mat, { 1.f, 0.f, -8.f }, 0, 6);
			fx.add_mesh(world, "mix_box", k_box_geom, k_box_vertices, 12, mix_mat, { -1.f, 0.f, -4.f }, 0, 12);
		}

		if (parts.sky) {
			fx.add_skybox(world);
		}
		if (parts.debug_lines) {
			fx.add_skeleton_debug_line(world, { 0.f, 0.f, -5.f }, { 0.f, 2.f, -5.f });
		}
	}

	std::vector<std::string> pass_names(const recorded_frame& frame)
	{
		std::vector<std::string> names;
		names.reserve(frame.passes.size());
		for (const recorded_pass& pass : frame.passes) names.push_back(pass.name);
		return names;
	}

	bool draws_lines(const recorded_frame& frame)
	{
		return std::ranges::any_of(frame.passes, [](const recorded_pass& pass) {
			return std::ranges::any_of(pass.draws, [](const recorded_draw& d) { return d.pipeline.topology == drv::RENDER_MODE::LINE; });
		});
	}

	bool has_define(const recorded_shader_program& prog, std::string_view def)
	{
		return std::ranges::find(prog.defines, def) != prog.defines.end();
	}
}

BOOST_AUTO_TEST_SUITE(RndPipelineCallFixtureTests)

BOOST_AUTO_TEST_CASE(FullScene_SingleScreenCamera_RecordsExact6DriverPasses)
{
	pipeline_call_fixture fx;
	auto& world = fx.add_world("main");
	fx.add_camera(world, 0, k_vp);
	populate_full_scene(fx, world);

	const recorded_frame frame = fx.capture_frame();
	// The whole frame, as the new pipeline path must record it too.
	check_golden(frame, "single_screen");
	// frame_upload does no render pass; the 6 GPU render passes are:
	// 0: prepass, 1: opaque_screen, 2: sky_screen, 3: transparent, 4: compose, 5: debug_screen, over the transparent draws (#566).
	BOOST_REQUIRE_EQUAL(frame.passes.size(), 6u);
	for (const recorded_pass& pass : frame.passes) {
		BOOST_TEST(pass.ended);
	}
	const std::vector<std::string> expected_names{ "prepass", "opaque_screen", "sky_screen", "transparent", "compose", "debug_screen" };
	BOOST_TEST(pass_names(frame) == expected_names, boost::test_tools::per_element());


	// Pass 0: z_prepass -> D32 depth target cleared, opaque + mix (2 draws), z_prepass program, LESS + write.
	{
		const recorded_pass& p = frame.passes[0];
		BOOST_TEST(!p.backbuffer);
		BOOST_TEST((p.render_area == k_vp));
		BOOST_TEST(p.colors.empty());
		BOOST_REQUIRE(p.depth.has_value());
		BOOST_TEST(logical_target(p.depth->target.view()) == "depth");
		BOOST_TEST((p.depth->format == drv::texture_format::D32));
		BOOST_TEST((p.depth->size == k_vp_size));
		BOOST_TEST((p.depth->load == drv::load_op::clear));

		BOOST_REQUIRE_EQUAL(p.draws.size(), 2u);
		for (const recorded_draw& d : p.draws) {
			BOOST_TEST((d.viewport == k_vp));
			BOOST_TEST((d.pipeline.depth == drv::depth_state{ true, true, drv::depth_state::func::LESS }));
			BOOST_TEST((d.pipeline.polygon == drv::polygon_mode::FILL));
			BOOST_TEST(!d.pipeline.cull.enabled);
			BOOST_TEST(d.pipeline.blend.empty());
			// A stage's title is its file name with the program's defines before the extension (rnd_scene_shader_desc.cpp).
			const bool split = has_define(d.pipeline.shader, "ALPHA_SPLIT");
			BOOST_TEST(d.pipeline.shader.vertex_title
				== (split ? "z_prepass{ ALPHA_SPLIT | OPAQUE }.vert" : "z_prepass{ ALPHA_TEST | OPAQUE }.vert"));
			BOOST_TEST(d.pipeline.shader.fragment_title
				== (split ? "z_prepass{ ALPHA_SPLIT | OPAQUE }.frag" : "z_prepass{ ALPHA_TEST | OPAQUE }.frag"));
			BOOST_TEST(has_define(d.pipeline.shader, "OPAQUE"));
		}
	}

	// Pass 1: opaque (screen) -> backbuffer cleared in viewport render_area, depth LEQUAL + write=true, 2 draws (opaque + mix).
	{
		const recorded_pass& p = frame.passes[1];
		BOOST_TEST(p.backbuffer);
		BOOST_TEST((p.render_area == k_vp));
		BOOST_REQUIRE_EQUAL(p.colors.size(), 1u);
		BOOST_TEST((p.colors[0].load == drv::load_op::clear));
		BOOST_REQUIRE(p.depth.has_value());
		BOOST_TEST((p.depth->load == drv::load_op::clear));
		BOOST_REQUIRE_EQUAL(p.draws.size(), 2u);
		for (const recorded_draw& d : p.draws) {
			BOOST_TEST((d.viewport == k_vp));
			BOOST_TEST((d.pipeline.depth == drv::depth_state{ true, true, drv::depth_state::func::LEQUAL }));
			BOOST_TEST(has_define(d.pipeline.shader, "OPAQUE"));
		}
		const bool saw_mix_opaque = std::ranges::any_of(p.draws, [](const recorded_draw& d) {
			return d.pipeline.shader.fragment_title == "mix_opaque_trans_scene{ ALPHA_SPLIT | OPAQUE }.frag"
				&& has_define(d.pipeline.shader, "ALPHA_SPLIT") && has_define(d.pipeline.shader, "OPAQUE")
				&& d.index_count == 12u && d.base_index == 12u;
		});
		BOOST_TEST(saw_mix_opaque);
	}

	// Pass 2: skybox (screen) -> backbuffer loaded, depth LEQUAL + write=false, 36 indices on cube VAO.
	{
		const recorded_pass& p = frame.passes[2];
		BOOST_TEST(p.backbuffer);
		BOOST_REQUIRE_EQUAL(p.colors.size(), 1u);
		BOOST_TEST((p.colors[0].load == drv::load_op::load));
		BOOST_REQUIRE(p.depth.has_value());
		BOOST_TEST((p.depth->load == drv::load_op::load));
		BOOST_REQUIRE_EQUAL(p.draws.size(), 1u);
		BOOST_TEST(p.draws[0].index_count == 36u);
		BOOST_TEST((p.draws[0].pipeline.depth == drv::depth_state{ true, false, drv::depth_state::func::LEQUAL }));
		BOOST_TEST(p.draws[0].pipeline.shader.vertex_title == "sky{ ALPHA_TEST }.vert");
		BOOST_TEST(p.draws[0].pipeline.shader.fragment_title == "sky{ ALPHA_TEST }.frag");
	}

	// Pass 3: transparent (WBOIT) -> MRT accum (RGBA16F clear 0, ONE/ONE) + reveal (R8 clear 1, ZERO/ONE_MINUS_SRC_COLOR) + depth D32 load, 2 draws (trans + mix).
	{
		const recorded_pass& p = frame.passes[3];
		BOOST_TEST(!p.backbuffer);
		BOOST_REQUIRE_EQUAL(p.colors.size(), 2u);
		BOOST_TEST(logical_target(p.colors[0].target.view()) == "accum");
		BOOST_TEST((p.colors[0].format == drv::texture_format::RGBA16F));
		BOOST_TEST((p.colors[0].load == drv::load_op::clear));
		BOOST_TEST((p.colors[0].clear_color == glm::vec4{ 0.f }));
		BOOST_TEST(logical_target(p.colors[1].target.view()) == "reveal");
		BOOST_TEST((p.colors[1].format == drv::texture_format::R8));
		BOOST_TEST((p.colors[1].load == drv::load_op::clear));
		BOOST_TEST((p.colors[1].clear_color == glm::vec4{ 1.f }));
		BOOST_REQUIRE(p.depth.has_value());
		BOOST_TEST(logical_target(p.depth->target.view()) == "depth");
		BOOST_TEST((p.depth->load == drv::load_op::load));

		BOOST_REQUIRE_EQUAL(p.draws.size(), 2u);
		for (const recorded_draw& d : p.draws) {
			BOOST_TEST((d.pipeline.depth == drv::depth_state{ true, false, drv::depth_state::func::LEQUAL }));
			BOOST_REQUIRE_EQUAL(d.pipeline.blend.size(), 2u);
			BOOST_TEST((d.pipeline.blend[0] == drv::blend_state{ true, drv::blend_state::factor::ONE, drv::blend_state::factor::ONE }));
			BOOST_TEST((d.pipeline.blend[1] == drv::blend_state{ true, drv::blend_state::factor::ZERO, drv::blend_state::factor::ONE_MINUS_SRC_COLOR }));
			BOOST_TEST(!has_define(d.pipeline.shader, "OPAQUE"));
		}
		// Farther transparent draw (z = -8, index_count 18, base_index 6) sorts before nearer mix draw (z = -4, index_count 12, base_index 12).
		BOOST_TEST(p.draws[0].index_count == 18u);
		BOOST_TEST(p.draws[0].base_index == 6u);
		BOOST_TEST(p.draws[1].index_count == 12u);
		BOOST_TEST(p.draws[1].base_index == 12u);
	}

	// Pass 4: composition -> backbuffer loaded, ALWAYS depth without write, SRC_ALPHA / ONE_MINUS_SRC_ALPHA, 6 indices fullscreen quad.
	{
		const recorded_pass& p = frame.passes[4];
		BOOST_TEST(p.backbuffer);
		BOOST_REQUIRE(!p.colors.empty());
		BOOST_TEST((p.colors[0].load == drv::load_op::load));
		BOOST_REQUIRE_EQUAL(p.draws.size(), 1u);
		BOOST_TEST(p.draws[0].index_count == 6u);
		BOOST_TEST((p.draws[0].pipeline.depth == drv::depth_state{ true, false, drv::depth_state::func::ALWAYS }));
		BOOST_REQUIRE_EQUAL(p.draws[0].pipeline.blend.size(), 1u);
		BOOST_TEST((p.draws[0].pipeline.blend[0]
			== drv::blend_state{ true, drv::blend_state::factor::SRC_ALPHA, drv::blend_state::factor::ONE_MINUS_SRC_ALPHA }));
		BOOST_TEST(p.draws[0].pipeline.shader.vertex_title == "composition.vert");
		BOOST_TEST(p.draws[0].pipeline.shader.fragment_title == "composition.frag");
	}

	// Pass 5: debug (skeleton lines) runs after the composition. LINE topology, depth disabled, 2 indices for 1 line.
	{
		const recorded_pass& p = frame.passes[5];
		BOOST_TEST(p.backbuffer);
		BOOST_REQUIRE(!p.colors.empty());
		BOOST_TEST((p.colors[0].load == drv::load_op::load));
		BOOST_REQUIRE_EQUAL(p.draws.size(), 1u);
		BOOST_TEST((p.draws[0].pipeline.topology == drv::RENDER_MODE::LINE));
		BOOST_TEST(!p.draws[0].pipeline.depth.enabled);
		BOOST_TEST(!p.draws[0].pipeline.depth.write_mask);
		BOOST_TEST(p.draws[0].index_count == 2u);
		BOOST_TEST(p.draws[0].pipeline.shader.vertex_title == "debug_line.vert");
		BOOST_TEST(p.draws[0].pipeline.shader.fragment_title == "debug_line.frag");
	}

	// Consecutive steady-state frames produce identical recorded_frame values (operator== check for PR 2).
	const recorded_frame second = fx.capture_frame(0);
	BOOST_TEST((frame == second));
}

BOOST_AUTO_TEST_CASE(FullScene_SingleTextureTargetCamera_UsesPrepassDepthWithoutWriteInOpaque)
{
	pipeline_call_fixture fx;
	auto& world = fx.add_world("offscreen");
	const res::tag color_rt(res::tag::memory, "__offscreen_color_rt");
	auto& cam = fx.add_camera(world, 0, k_vp, color_rt);
	cam.wireframe = true; // also exercises scene_polygon(camera) = LINE vs FILL on sky/composition
	populate_full_scene(fx, world);

	const recorded_frame frame = fx.capture_frame();
	// The whole frame, as the new pipeline path must record it too.
	check_golden(frame, "single_texture");
	BOOST_REQUIRE_EQUAL(frame.passes.size(), 6u);


	// Pass 0: z_prepass -> wireframe polygon = LINE.
	BOOST_TEST(!frame.passes[0].backbuffer);
	BOOST_REQUIRE(!frame.passes[0].draws.empty());
	BOOST_TEST((frame.passes[0].draws[0].pipeline.polygon == drv::polygon_mode::LINE));

	// Pass 1: opaque_texture -> color_rt (RGBA8) cleared in the view's rectangle, depth = the prepass's loaded with write_mask = false!
	{
		const recorded_pass& p = frame.passes[1];
		BOOST_TEST(!p.backbuffer);
		BOOST_TEST((p.render_area == k_vp));
		BOOST_REQUIRE_EQUAL(p.colors.size(), 1u);
		BOOST_TEST((p.colors[0].target == color_rt));
		BOOST_TEST((p.colors[0].format == drv::texture_format::RGBA8));
		BOOST_TEST((p.colors[0].size == k_vp_size));
		BOOST_TEST((p.colors[0].load == drv::load_op::clear));
		BOOST_REQUIRE(p.depth.has_value());
		BOOST_TEST(logical_target(p.depth->target.view()) == "depth");
		BOOST_TEST((p.depth->format == drv::texture_format::D32));
		BOOST_TEST((p.depth->load == drv::load_op::load));
		BOOST_REQUIRE_EQUAL(p.draws.size(), 2u);
		BOOST_TEST((p.draws[0].pipeline.depth == drv::depth_state{ true, false, drv::depth_state::func::LEQUAL }));
		BOOST_TEST((p.draws[0].pipeline.polygon == drv::polygon_mode::LINE));
	}

	// Pass 2: sky_texture -> color_rt + the prepass's depth, polygon = FILL even when camera.wireframe is true!
	{
		const recorded_pass& p = frame.passes[2];
		BOOST_TEST(!p.backbuffer);
		BOOST_REQUIRE_EQUAL(p.colors.size(), 1u);
		BOOST_TEST((p.colors[0].target == color_rt));
		BOOST_TEST((p.colors[0].load == drv::load_op::load));
		BOOST_REQUIRE(p.depth.has_value());
		BOOST_TEST(logical_target(p.depth->target.view()) == "depth");
		BOOST_TEST((p.depth->load == drv::load_op::load));
		BOOST_REQUIRE_EQUAL(p.draws.size(), 1u);
		BOOST_TEST((p.draws[0].pipeline.polygon == drv::polygon_mode::FILL));
	}

	// Pass 4: composition -> color_rt only (no depth_stencil attached for offscreen composition!), polygon = FILL.
	{
		const recorded_pass& p = frame.passes[4];
		BOOST_TEST(!p.backbuffer);
		BOOST_REQUIRE_EQUAL(p.colors.size(), 1u);
		BOOST_TEST((p.colors[0].target == color_rt));
		BOOST_TEST((p.colors[0].load == drv::load_op::load));
		BOOST_TEST(!p.depth.has_value());
		BOOST_REQUIRE_EQUAL(p.draws.size(), 1u);
		BOOST_TEST((p.draws[0].pipeline.polygon == drv::polygon_mode::FILL));
	}

	// Pass 5: debug_texture -> color_rt + the prepass's depth attached, depth test disabled.
	{
		const recorded_pass& p = frame.passes[5];
		BOOST_TEST(!p.backbuffer);
		BOOST_REQUIRE_EQUAL(p.colors.size(), 1u);
		BOOST_TEST((p.colors[0].target == color_rt));
		BOOST_REQUIRE(p.depth.has_value());
		BOOST_TEST(logical_target(p.depth->target.view()) == "depth");
	}
}

BOOST_AUTO_TEST_CASE(EmptyTransparentQueue_SkipsTransparentPassAndCompositionWhenTargetsNeverCreated)
{
	pipeline_call_fixture fx;
	auto& world = fx.add_world("opaque_only");
	fx.add_camera(world, 0, k_vp);
	populate_full_scene(fx, world, k_no_transparent);

	const recorded_frame frame = fx.capture_frame();
	// The whole frame, as the new pipeline path must record it too.
	check_golden(frame, "empty_transparent");
	// Only 4 passes run: z_prepass, opaque, skybox, debug. Both transparent and composition are skipped!
	BOOST_REQUIRE_EQUAL(frame.passes.size(), 4u);
	const std::vector<std::string> expected_names{ "prepass", "opaque_screen", "sky_screen", "debug_screen" };
	BOOST_TEST(pass_names(frame) == expected_names, boost::test_tools::per_element());
	BOOST_TEST(frame.passes[0].colors.empty()); // z_prepass
	BOOST_TEST(frame.passes[1].backbuffer);     // opaque
	BOOST_REQUIRE(!frame.passes[1].colors.empty());
	BOOST_TEST((frame.passes[1].colors[0].load == drv::load_op::clear));
	BOOST_REQUIRE(!frame.passes[2].draws.empty());
	BOOST_TEST(frame.passes[2].draws[0].pipeline.shader.fragment_title == "sky{ ALPHA_TEST }.frag");
	BOOST_REQUIRE(!frame.passes[3].draws.empty());
	BOOST_TEST((frame.passes[3].draws[0].pipeline.topology == drv::RENDER_MODE::LINE));
}

namespace
{
	// A module's pass (add_render_pass): counts the views it is run for.
	class counting_pass final : public rnd::render_pass_interface
	{
	public:
		void execute(rnd::render_context&, rnd::driver::driver_interface&) override { ++runs; }
		int runs = 0;
	};
}

// A pipeline with problems runs none of its passes (EPIC-85 section 7, #1620): the frame still begins and ends, and the
// passes added with add_render_pass still run, but no render pass of the pipeline begins.
BOOST_AUTO_TEST_CASE(AFailedPipeline_BeginsNoPipelinePass_AndTheAddedPassesStillRun)
{
	pipeline_call_fixture fx;
	auto& world = fx.add_world("failed");
	fx.add_camera(world, 0, k_vp);
	populate_full_scene(fx, world);

	rnd::compiled_pipeline broken;
	broken.source = res::tag{ "memory://t/broken.pipeline.desc" };
	rnd::pipeline_problem problem;
	problem.code = "pipeline.broken";
	problem.message = "broken on purpose";
	broken.problems.push_back(problem);
	auto& render = fx.storage.require<rnd::render_system>();
	BOOST_TEST(!render.set_pipeline(broken).empty());
	const auto added = std::make_shared<counting_pass>();
	render.add_render_pass(added);

	const recorded_frame frame = fx.capture_frame();
	render.remove_render_pass(added);
	BOOST_TEST(frame.passes.empty());
	// Once in each frame: two of warm-up and the recorded one.
	BOOST_TEST(added->runs == 3);
}

namespace
{
	// The engine's default pipeline with its z-prepass drawing the mode `mode`.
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

// A shader that declares the pass's mode draws the prepass with its own program and the mode's defines (#1620 PR 3); the
// other materials keep the engine's program.
BOOST_AUTO_TEST_CASE(AShaderThatDeclaresDepthOnly_DrawsThePrepassWithItsOwnProgram)
{
	pipeline_call_fixture fx;
	auto& world = fx.add_world("modes");
	fx.add_camera(world, 0, k_vp);
	auto& rs = fx.storage.require<res::resource_system>();
	BOOST_REQUIRE(rs.store(res::tag::make("shaders/__with_depth_only__.shader.desc"), test_util::to_bytes(std::string{
		R"({"__type":"shader_desc","__version":1,"vertex":"res://shaders/scene.vert","fragment":"res://shaders/scene.frag",)"
		R"("passes":{"depth_only":{"defines":["DEPTH_MODE_1620"]}}})" })));
	const auto own = fx.make_material("own_mode", scn::pass_queue::OPAQUE, "shaders/__with_depth_only__.shader.desc");
	const auto plain = fx.make_material("no_mode", scn::pass_queue::OPAQUE, "shaders/scene.shader.desc");
	fx.add_mesh(world, "own_box", k_box_geom, k_box_vertices, k_box_indices, own, { 0.f, 0.f, -6.f });
	fx.add_mesh(world, "plain_box", k_box_geom, k_box_vertices, 12, plain, { 1.f, 0.f, -6.f });

	const recorded_frame frame = fx.capture_frame();
	BOOST_REQUIRE(!frame.passes.empty());
	BOOST_REQUIRE_EQUAL(frame.passes[0].draws.size(), 2u);
	const auto has_mode = [](const recorded_draw& d) {
		return std::ranges::find(d.pipeline.shader.defines, "DEPTH_MODE_1620") != d.pipeline.shader.defines.end();
	};
	for (const recorded_draw& d : frame.passes[0].draws) {
		const bool is_own = d.index_count == k_box_indices;
		BOOST_TEST(has_mode(d) == is_own);
		BOOST_TEST(d.pipeline.shader.vertex_title.starts_with(is_own ? "scene" : "z_prepass"));
	}
	// The mode is the prepass's alone.
	BOOST_REQUIRE(frame.passes.size() > 1u);
	BOOST_TEST(std::ranges::none_of(frame.passes[1].draws, has_mode));
}

// No mode and no engine program: the pass leaves the objects out, and Problems has a row for each shader of the opaque
// queue, once. The sky's shader lacks the mode too, but no pass of it asks for the sky.
BOOST_AUTO_TEST_CASE(AModeNobodyHas_LeavesTheObjectsOutAndIsAProblemOncePerShader)
{
	pipeline_call_fixture fx;
	auto& world = fx.add_world("no_mode");
	fx.add_camera(world, 0, k_vp);
	populate_full_scene(fx, world);
	auto& render = fx.storage.require<rnd::render_system>();
	BOOST_TEST(render.set_pipeline(default_pipeline_with_mode(fx, "nobody_has_it")).empty());

	const recorded_frame frame = fx.capture_frame();
	const auto prepass = std::ranges::find(frame.passes, "prepass", &recorded_pass::name);
	BOOST_REQUIRE(prepass != frame.passes.end());
	BOOST_TEST(prepass->draws.empty());
	const auto opaque = std::ranges::find(frame.passes, "opaque_screen", &recorded_pass::name);
	BOOST_REQUIRE(opaque != frame.passes.end());
	BOOST_TEST(!opaque->draws.empty());

	// The fixture's pinned materials have no tag of their own: the rows differ by their shader.
	std::vector<std::string> shaders;
	for (const rnd::shader_problem& problem : render.shader_problems()) {
		if (problem.code != rnd::k_no_pass_mode_code) continue;
		BOOST_TEST(problem.message.find("nobody_has_it") != std::string::npos);
		shaders.push_back(problem.file.string());
	}
	std::ranges::sort(shaders);
	const std::vector<std::string> expected{ "res://shaders/mix_opaque_trans_scene.shader.desc", "res://shaders/scene.shader.desc" };
	BOOST_TEST(shaders == expected, boost::test_tools::per_element());

	// The default pipeline again: every material has the engine's depth_only, the problems go.
	BOOST_TEST(render.set_pipeline(default_pipeline_with_mode(fx, "depth_only")).empty());
	BOOST_TEST(std::ranges::none_of(render.shader_problems(), [](const rnd::shader_problem& p) { return p.code == rnd::k_no_pass_mode_code; }));
}

namespace
{
	// The texel coordinates (attribute 2) of the corners of a fullscreen quad, as the draw handed them to the shader.
	std::vector<glm::vec2> quad_texels(const recorded_draw& draw)
	{
		struct corner { glm::vec3 position; glm::vec3 normal; glm::vec2 texel; };
		std::vector<glm::vec2> out;
		const std::vector<std::byte>& bytes = draw.geometry.small_vertices;
		for (std::size_t at = 0; at + sizeof(corner) <= bytes.size(); at += sizeof(corner)) {
			corner c{};
			std::memcpy(&c, bytes.data() + at, sizeof(corner));
			out.push_back(c.texel);
		}
		return out;
	}
}

// #1688: a camera with an offset draws into its own targets from their corner and into the window at its offset, and the OIT
// resolve reads accum and reveal from the corner too: reading at the window position would leave them.
BOOST_AUTO_TEST_CASE(AnOffsetScreenCamera_DrawsItsTargetsFromTheCornerAndResolvesFromThere)
{
	pipeline_call_fixture fx;
	auto& world = fx.add_world("offset");
	const glm::ivec4 vp{ 8, 12, 320, 200 };
	fx.add_camera(world, 0, vp);
	populate_full_scene(fx, world);

	const recorded_frame frame = fx.capture_frame();	// with no validation error
	check_golden(frame, "offset_screen");
	const glm::ivec4 whole{ 0, 0, 320, 200 };
	for (const recorded_pass& pass : frame.passes) {
		BOOST_TEST_CONTEXT("pass " << pass.name) {
			for (const recorded_draw& d : pass.draws) {
				BOOST_TEST((d.viewport == (pass.backbuffer ? vp : whole)));
			}
		}
	}
	const auto composed = std::ranges::find(frame.passes, "compose", &recorded_pass::name);
	BOOST_REQUIRE(composed != frame.passes.end());
	const recorded_pass& compose = *composed;
	BOOST_REQUIRE_EQUAL(compose.draws.size(), 1u);
	const std::vector<glm::vec2> texels = quad_texels(compose.draws[0]);
	const std::vector<glm::vec2> expected{ { 0.f, 0.f }, { 0.f, 200.f }, { 320.f, 200.f }, { 320.f, 0.f } };
	BOOST_CHECK(texels == expected);
}

BOOST_AUTO_TEST_CASE(AViewsRectangle_IsTheWholeOfATargetOfItsSizeAndTheViewportInALargerOne)
{
	const glm::ivec4 viewport{ 256, 16, 320, 200 };
	BOOST_CHECK((rnd::view_rect_in({ 320, 200 }, viewport) == glm::ivec4{ 0, 0, 320, 200 }));
	BOOST_CHECK((rnd::view_rect_in({ 1024, 1024 }, viewport) == viewport));
}

namespace
{
	// Adds to every packet, after the scene's extractor, a quad of the frame's vertex stream to each list. The quad of the
	// opaque draw is the first of the packet's two.
	struct stream_extractor final : rnd::extractor_interface
	{
		res::res_handle<scn::material_desc> opaque;
		res::res_handle<scn::material_desc> transparent;
		bool enabled = true;
		std::uint32_t skipped_indices = 0;

		void extract(rnd::frame_context& context) override
		{
			if (!enabled) return;
			auto& stream = context.data.require<rnd::frame_stream>();
			const auto draw_of = [&](const res::res_handle<scn::material_desc>& material) {
				const rnd::stream_quad quad{};
				const rnd::stream_range range = stream.append_quads({ &quad, 1 });
				rnd::draw_call_t draw;
				draw.geometry = rnd::frame_stream_geometry;
				draw.material = context.materials->acquire(material.get_sync(), false, false);
				draw.ind_begin = range.ind_begin + skipped_indices;
				draw.indices_count = range.indices_count;
				return draw;
			};
			for (rnd::render_packet_t& packet : context.data.require<std::pmr::vector<rnd::render_packet_t>>()) {
				packet.opaque_draws.push_back(draw_of(opaque));
				packet.transparent_draws.push_back(draw_of(transparent));
			}
		}
	};

	struct stream_fixture : pipeline_call_fixture
	{
		stream_fixture()
		{
			world = &add_world("stream");
			add_camera(*world, 0, k_vp);
			BOOST_REQUIRE(storage.require<res::resource_system>().store(res::tag::make("shaders/__stream__.shader.desc"),
				test_util::to_bytes(std::string{ R"({"__type":"shader_desc","__version":1,"vertex":"res://shaders/scene.vert",)"
					R"("fragment":"res://shaders/scene.frag","passes":{"depth_only":{"defines":["STREAM_DEPTH"]}}})" })));
			extractor->opaque = make_material("stream_opaque", scn::pass_queue::OPAQUE, "shaders/__stream__.shader.desc");
			extractor->transparent = make_material("stream_transparent", scn::pass_queue::TRANSPARENT,
				"shaders/mix_opaque_trans_scene.shader.desc");
			storage.require<rnd::frame_assembler>().add_extractor(extractor);
		}

		static std::vector<recorded_draw> stream_draws(const recorded_frame& frame, std::string_view pass_name)
		{
			std::vector<recorded_draw> out;
			for (const recorded_pass& pass : frame.passes) {
				if (pass.name != pass_name) continue;
				std::ranges::copy_if(pass.draws, std::back_inserter(out),
					[](const recorded_draw& draw) { return draw.geometry.stride == sizeof(rnd::stream_vertex); });
			}
			return out;
		}

		std::vector<rnd::shader_problem> mode_rows()
		{
			std::vector<rnd::shader_problem> rows = storage.require<rnd::render_system>().shader_problems();
			std::erase_if(rows, [](const rnd::shader_problem& problem) { return problem.code != rnd::k_no_pass_mode_code; });
			return rows;
		}

		scn::world_context* world = nullptr;
		std::shared_ptr<stream_extractor> extractor = std::make_shared<stream_extractor>();
	};
}

// #1623: the draws of the frame's vertex stream go through the queues as the meshes do, each with its range of the one stream.
BOOST_FIXTURE_TEST_CASE(StreamDraws_AreDrawnFromTheStream_InTheirQueues, stream_fixture)
{
	add_mesh(*world, "box", k_box_geom, k_box_vertices, k_box_indices,
		make_material("box", scn::pass_queue::OPAQUE, "shaders/scene.shader.desc"), { 0.f, 0.f, -6.f });

	const recorded_frame frame = capture_frame();
	for (const std::string_view pass : { "prepass", "opaque_screen", "transparent" }) {
		BOOST_TEST_CONTEXT("pass " << pass) {
			const std::vector<recorded_draw> draws = stream_draws(frame, pass);
			BOOST_REQUIRE_EQUAL(draws.size(), 1u);
			BOOST_TEST(draws[0].index_count == 6u);
			BOOST_TEST(draws[0].base_vertex == 0u);
			BOOST_TEST(draws[0].base_index == (pass == "transparent" ? 6u : 0u));
		}
	}
	const recorded_draw prepass_draw = stream_draws(frame, "prepass").at(0);
	BOOST_TEST(std::ranges::count(prepass_draw.pipeline.shader.defines, "STREAM_DEPTH") == 1);
	const auto prepass = std::ranges::find(frame.passes, "prepass", &recorded_pass::name);
	BOOST_REQUIRE(prepass != frame.passes.end());
	BOOST_TEST(prepass->draws.size() == 2u);
	BOOST_TEST(mode_rows().empty());
}

// The engine's depth_only reads the vertex of a scene mesh: the prepass leaves the stream's draw out and says so once, and
// still draws a mesh of the same material.
BOOST_FIXTURE_TEST_CASE(AStreamDrawWithoutADeclaredMode_IsLeftOutOfThePrepass_NotItsMaterialsMeshes, stream_fixture)
{
	extractor->opaque = make_material("undeclared", scn::pass_queue::OPAQUE, "shaders/scene.shader.desc");
	add_mesh(*world, "box", k_box_geom, k_box_vertices, k_box_indices, extractor->opaque, { 0.f, 0.f, -6.f });

	const recorded_frame frame = capture_frame();
	BOOST_TEST(stream_draws(frame, "prepass").empty());
	BOOST_TEST(stream_draws(frame, "opaque_screen").size() == 1u);
	const auto prepass = std::ranges::find(frame.passes, "prepass", &recorded_pass::name);
	BOOST_REQUIRE(prepass != frame.passes.end());
	BOOST_TEST(prepass->draws.size() == 1u);

	const std::vector<rnd::shader_problem> rows = mode_rows();
	BOOST_REQUIRE_EQUAL(rows.size(), 1u);
	BOOST_TEST(rows[0].message.find("frame stream geometry") != std::string::npos);
	BOOST_TEST(rows[0].file.view() == "res://shaders/scene.shader.desc");
}

// #1623: the frame has one stream: two views in one frame draw from it, each its own ranges.
BOOST_FIXTURE_TEST_CASE(TwoViews_DrawTheirOwnRangesOfTheOneStream, stream_fixture)
{
	add_camera(*world, 0, { 0, 0, 64, 48 });
	const recorded_frame frame = capture_frame();
	for (const std::string_view pass : { "prepass", "opaque_screen", "transparent" }) {
		BOOST_TEST_CONTEXT("pass " << pass) {
			const std::vector<recorded_draw> draws = stream_draws(frame, pass);
			BOOST_REQUIRE_EQUAL(draws.size(), 2u);
			BOOST_TEST(draws[0].index_count == 6u);
			BOOST_TEST(draws[1].index_count == 6u);
			// A packet's opaque quad and its transparent one are neighbours; the other packet's follow.
			const unsigned int offset = pass == "transparent" ? 6u : 0u;
			BOOST_TEST(std::min(draws[0].base_index, draws[1].base_index) == offset);
			BOOST_TEST(std::max(draws[0].base_index, draws[1].base_index) == offset + 12u);
			BOOST_TEST((draws[0].viewport != draws[1].viewport));
			// One vertex array, with the quads of both views.
			BOOST_TEST((draws[0].geometry == draws[1].geometry));
			BOOST_TEST(draws[0].geometry.vertex_bytes >= 4 * sizeof(rnd::stream_quad));
		}
	}
}

BOOST_FIXTURE_TEST_CASE(ARangePastTheStream_AndAFrameWithoutAStream_DrawNothingFromIt, stream_fixture)
{
	// The opaque draw takes the transparent one's range, the transparent one a range past the end.
	extractor->skipped_indices = 6;
	const recorded_frame past = capture_frame();
	BOOST_REQUIRE_EQUAL(stream_draws(past, "opaque_screen").size(), 1u);
	BOOST_TEST(stream_draws(past, "opaque_screen")[0].base_index == 6u);
	BOOST_TEST(stream_draws(past, "transparent").empty());

	extractor->enabled = false;
	const recorded_frame without = capture_frame();
	BOOST_TEST(stream_draws(without, "opaque_screen").empty());
}

namespace
{
	// Runs `edit` on every packet after the scene's extractor.
	struct packet_editor final : rnd::extractor_interface
	{
		std::function<void(rnd::frame_context&, rnd::render_packet_t&)> edit;

		void extract(rnd::frame_context& context) override
		{
			for (rnd::render_packet_t& packet : context.data.require<std::pmr::vector<rnd::render_packet_t>>()) edit(context, packet);
		}
	};

	const recorded_pass& pass_named(const recorded_frame& frame, std::string_view name)
	{
		const auto pass = std::ranges::find(frame.passes, name, &recorded_pass::name);
		BOOST_REQUIRE(pass != frame.passes.end());
		return *pass;
	}
}

// #1623: the texture a draw gives in place of sampler 0 is bound in the prepass as in the colour pass: a cutout discards by
// the same texture in both.
BOOST_AUTO_TEST_CASE(ADrawsOwnTexture_IsBoundInThePrepassAndInTheColourPass)
{
	pipeline_call_fixture fx;
	auto& world = fx.add_world("own_texture");
	fx.add_camera(world, 0, k_vp);
	fx.add_mesh(world, "box", k_box_geom, k_box_vertices, k_box_indices,
		fx.make_material("card", scn::pass_queue::OPAQUE, "shaders/scene.shader.desc"), { 0.f, 0.f, -6.f });
	const res::tag card{ res::tag::memory, "fixture/card_texture" };
	const auto editor = std::make_shared<packet_editor>();
	editor->edit = [&](rnd::frame_context& context, rnd::render_packet_t& packet) {
		rnd::texture_id id = context.textures->id_of(card);
		if (!context.textures->is_ready(id)) {
			id = context.textures->generate(card, { 2, 2 }, rnd::driver::texture_header::TYPE::RGBA8, std::vector<unsigned char>(16, 255));
		}
		rnd::per_draw_params own;
		own.texture = id;
		packet.per_draw.push_back(own);
		packet.opaque_draws.at(0).per_draw.index = 0;
	};
	fx.storage.require<rnd::frame_assembler>().add_extractor(editor);

	const recorded_frame frame = fx.capture_frame();
	for (const std::string_view name : { "prepass", "opaque_screen" }) {
		BOOST_TEST_CONTEXT("pass " << name) {
			const std::vector<std::string>& bound = pass_named(frame, name).bound_textures;
			BOOST_TEST(std::ranges::count(bound, std::string{ card.view() }) == 1);
		}
	}
}

// #1788: a mirrored draw asks for the other side to be culled. The shader of a skinned one takes the matrices of the bones and
// not that of the mesh, so theirs decide.
BOOST_AUTO_TEST_CASE(ACullingPass_TurnsTheSideOfAMirroredDraw_AndOfAMirroredSkeleton)
{
	pipeline_call_fixture fx;
	const res::tag pipeline{ res::tag::memory, "fixture_pipelines/cull.pipeline.desc" };
	BOOST_REQUIRE(fx.storage.require<res::resource_system>().store(pipeline, to_bytes(std::string{
		R"({"__type":"pipeline_desc","__version":1,"targets":{"depth":{"format":"D32","size":"view","camera":"depth_target"}},"passes":[)"
		R"({"name":"prepass","__parent":"engine://passes/depth_prepass.pass.desc"},)"
		R"({"name":"opaque","__parent":"engine://passes/opaque_screen.pass.desc","when":{"view":{"target_is_texture":false}},"state":{"cull":"back"}}]})" })));
	auto& world = fx.add_world("mirrored");
	fx.add_camera(world, 0, k_vp);
	auto& reg = world.state();
	reg.emplace<scn::camera_pipeline>(reg.view<scn::camera_component>().front()).pipeline = pipeline;
	const entt::entity box = fx.add_mesh(world, "box", k_box_geom, k_box_vertices, k_box_indices,
		fx.make_material("box", scn::pass_queue::OPAQUE, "shaders/scene.shader.desc"), { 0.f, 0.f, -6.f });

	const glm::mat4 mirror = glm::scale(glm::mat4{ 1.f }, glm::vec3{ -1.f, 1.f, 1.f });
	std::optional<glm::mat4> bone;
	const auto editor = std::make_shared<packet_editor>();
	editor->edit = [&bone](rnd::frame_context&, rnd::render_packet_t& packet) {
		if (!bone) return;
		rnd::draw_call_t& draw = packet.opaque_draws.at(0);
		draw.skin.index = static_cast<std::uint32_t>(packet.skins.size());
		packet.skins.push_back(res::tag{ res::tag::memory, "fixture/no.skin" });
		draw.bone_offset = static_cast<std::uint32_t>(packet.bones.matrices.size());
		draw.bone_count = 1;
		packet.bones.matrices.push_back(*bone);
	};
	fx.storage.require<rnd::frame_assembler>().add_extractor(editor);

	using side = drv::face_culling_state::mode;
	struct culled { const char* what; bool mesh_mirrored; std::optional<glm::mat4> bone; side cull; };
	for (const culled& each : { culled{ "a plain mesh", false, std::nullopt, side::BACK }, culled{ "a mirrored mesh", true, std::nullopt, side::FRONT },
			culled{ "mirrored bones", false, mirror, side::FRONT }, culled{ "plain bones", true, glm::mat4{ 1.f }, side::BACK } }) {
		BOOST_TEST_CONTEXT(each.what) {
			reg.get<scn::world_transform>(box).world[0].x = each.mesh_mirrored ? -1.f : 1.f;
			bone = each.bone;
			const recorded_frame frame = fx.capture_frame();
			const recorded_pass& pass = pass_named(frame, "opaque");
			BOOST_REQUIRE_EQUAL(pass.draws.size(), 1u);
			BOOST_TEST(pass.draws[0].pipeline.cull.enabled);
			BOOST_CHECK(pass.draws[0].pipeline.cull.cull_mode == each.cull);
		}
	}
}

// #1788: a mirrored camera sees the cube of the sky mirrored as everything else.
BOOST_AUTO_TEST_CASE(ACullingSkyPass_TurnsTheSideForAMirroredCamera)
{
	pipeline_call_fixture fx;
	const res::tag pipeline{ res::tag::memory, "fixture_pipelines/cull_sky.pipeline.desc" };
	BOOST_REQUIRE(fx.storage.require<res::resource_system>().store(pipeline, to_bytes(std::string{
		R"({"__type":"pipeline_desc","__version":1,"targets":{},"passes":[)"
		R"({"name":"opaque","__parent":"engine://passes/opaque_screen.pass.desc","when":{"view":{"target_is_texture":false}}},)"
		R"({"name":"sky","__parent":"engine://passes/sky_screen.pass.desc","when":{"view":{"target_is_texture":false}},"state":{"cull":"front"}}]})" })));
	auto& world = fx.add_world("sky");
	fx.add_camera(world, 0, k_vp);
	fx.add_skybox(world);
	auto& reg = world.state();
	const entt::entity camera = reg.view<scn::camera_component>().front();
	reg.emplace<scn::camera_pipeline>(camera).pipeline = pipeline;
	using side = drv::face_culling_state::mode;
	for (const float turn : { 1.f, -1.f }) {
		BOOST_TEST_CONTEXT("the camera's x " << turn) {
			reg.get<scn::world_transform>(camera).world[0].x = turn;
			const recorded_frame frame = fx.capture_frame(6);
			const recorded_pass& pass = pass_named(frame, "sky");
			BOOST_REQUIRE_EQUAL(pass.draws.size(), 1u);
			BOOST_CHECK(pass.draws[0].pipeline.cull.cull_mode == (turn > 0.f ? side::FRONT : side::BACK));
		}
	}
}

// #1788: a shadow pass that culls the lit sides does so for a mirrored caster too.
BOOST_AUTO_TEST_CASE(ACullingShadowPass_TurnsTheSideOfAMirroredCaster)
{
	pipeline_call_fixture fx;
	const res::tag pipeline{ res::tag::memory, "fixture_pipelines/cull_shadow.pipeline.desc" };
	BOOST_REQUIRE(fx.storage.require<res::resource_system>().store(pipeline, to_bytes(std::string{
		R"({"__type":"pipeline_desc","__version":1,"targets":{"depth":{"format":"D32","size":"view","camera":"depth_target"},)"
		R"("shadow":{"format":"D32F","size":"fixed","resolution":64,"sampler":{"filter":"linear","compare":true}}},"passes":[)"
		R"({"name":"shadow_map","__parent":"engine://passes/shadow_map.pass.desc","state":{"cull":"front"}},)"
		R"({"name":"prepass","__parent":"engine://passes/depth_prepass.pass.desc"},)"
		R"({"name":"opaque","__parent":"engine://passes/opaque_screen.pass.desc","when":{"view":{"target_is_texture":false}},"inputs":[{"name":"shadow"}]}]})" })));
	auto& world = fx.add_world("shadowed");
	fx.add_camera(world, 0, k_vp);
	auto& reg = world.state();
	reg.emplace<scn::camera_pipeline>(reg.view<scn::camera_component>().front()).pipeline = pipeline;
	auto& sun = reg.emplace<scn::directional_light>(reg.create());
	sun.direction = { 0.f, -1.f, -1.f, 0.f };
	sun.cast_shadows = true;
	const entt::entity box = fx.add_mesh(world, "box", k_box_geom, k_box_vertices, k_box_indices,
		fx.make_material("box", scn::pass_queue::OPAQUE, "shaders/scene.shader.desc"), { 0.f, 0.f, -6.f });

	using side = drv::face_culling_state::mode;
	for (const bool mirrored : { false, true }) {
		BOOST_TEST_CONTEXT((mirrored ? "mirrored" : "plain")) {
			reg.get<scn::world_transform>(box).world[0].x = mirrored ? -1.f : 1.f;
			const recorded_frame frame = fx.capture_frame();
			const recorded_pass& pass = pass_named(frame, "shadow_map");
			BOOST_REQUIRE_EQUAL(pass.draws.size(), 1u);
			BOOST_TEST(pass.draws[0].pipeline.cull.enabled);
			BOOST_CHECK(pass.draws[0].pipeline.cull.cull_mode == (mirrored ? side::BACK : side::FRONT));
		}
	}
}

// #1656: a text material names a white texture in slot 0 and its draws bring the page of the glyph atlas: that counts as a map,
// and the page takes its place.
BOOST_AUTO_TEST_CASE(AMaterialWithAPlaceholderInSlot0_TakesTheTextureOfTheDraw)
{
	pipeline_call_fixture fx;
	auto& world = fx.add_world("text_material");
	fx.add_camera(world, 0, k_vp);
	auto& rs = fx.storage.require<res::resource_system>();
	auto& render = fx.storage.require<rnd::render_system>();
	BOOST_REQUIRE(rs.store(res::tag::make("shaders/__glyphs__.frag"), test_util::to_bytes(std::string{
		"#version 450 core\n#include \"snk_common.glsl\"\n#include \"per_draw_lib.glsl\"\n"
		"SNK_TEX(2, 0) uniform sampler2D glyphs;\nout vec4 color;\n"
		"void main() { color = texture(glyphs, samplerUv(0, vec2(0.5))); }\n" })));
	const res::tag shader_tag = res::tag::make("shaders/__glyphs__.shader.desc");
	BOOST_REQUIRE(rs.store(shader_tag, test_util::to_bytes(std::string{
		R"({"__type":"shader_desc","__version":1,"vertex":"res://shaders/scene.vert","fragment":"res://shaders/__glyphs__.frag"})" })));

	const auto texture = [&](const char* name) {
		const res::tag tag{ res::tag::memory, name };
		return std::pair{ tag, render.get_texture_manager().generate(tag, { 2, 2 }, rnd::driver::texture_header::TYPE::RGBA8,
			std::vector<unsigned char>(16, 255)) };
	};
	const auto white = texture("fixture/white");
	const auto page = texture("fixture/glyph_page");
	scn::material_desc text;
	text.queue = scn::pass_queue::OPAQUE;
	text.shader = rs.require<rnd::shader_desc>(shader_tag);
	text.samplers_textures.push_back(white.first);
	const res::tag material_tag{ res::tag::memory, "fixture/text_material.desc" };
	rs.pin_resource(material_tag, scn::material_desc{ text });
	fx.add_mesh(world, "text", k_box_geom, k_box_vertices, 6, rs.require<scn::material_desc>(material_tag), { 0.f, 0.f, -6.f });

	bool with_page = false;
	const auto editor = std::make_shared<packet_editor>();
	editor->edit = [&](rnd::frame_context&, rnd::render_packet_t& packet) {
		if (!with_page) return;
		rnd::per_draw_params own;
		own.texture = page.second;
		packet.per_draw.push_back(own);
		packet.opaque_draws.at(0).per_draw.index = 0;
	};
	fx.storage.require<rnd::frame_assembler>().add_extractor(editor);

	const auto binds = [&](const res::tag& tag) {
		return std::ranges::count(pass_named(fx.capture_frame(), "opaque_screen").bound_textures, std::string{ tag.view() });
	};
	BOOST_TEST(binds(white.first) == 1);
	with_page = true;
	BOOST_TEST(binds(page.first) == 1);
	BOOST_TEST(binds(white.first) == 0);

	const auto shader = rs.require_sync<rnd::shader_desc>(shader_tag).get_sync();
	BOOST_REQUIRE(shader);
	const auto problem = rnd::per_draw_texture_problem(text, *shader, render.shader_object_reads());
	BOOST_REQUIRE(problem.has_value());
	BOOST_TEST(problem->empty(), *problem);
}

// #1623: `sort: hierarchy` draws in the order of the nodes, both queues as one; no other pipeline makes extraction walk them.
BOOST_AUTO_TEST_CASE(SortHierarchy_DrawsInTheOrderOfTheNodes_BothQueuesAsOne)
{
	pipeline_call_fixture fx;
	auto& world = fx.add_world("nodes");
	fx.add_camera(world, 0, k_vp);
	const auto opaque = fx.make_material("opaque", scn::pass_queue::OPAQUE, "shaders/scene.shader.desc");
	const auto blended = fx.make_material("blended", scn::pass_queue::TRANSPARENT, "shaders/mix_opaque_trans_scene.shader.desc");
	// Made in another order than the tree's, at depths that sort them in yet another. The index count names the node.
	const auto node = [&](std::size_t indices, const auto& material, float z) {
		return fx.add_mesh(world, "n" + std::to_string(indices), k_box_geom, k_box_vertices, indices, material, { 0.f, 0.f, z });
	};
	const entt::entity last = node(24, opaque, -2.f);
	const entt::entity grandchild = node(18, blended, -9.f);
	const entt::entity outside = node(30, opaque, -1.f);
	const entt::entity first = node(6, opaque, -8.f);
	const entt::entity second = node(12, opaque, -4.f);
	auto& reg = world.state();
	const entt::entity root = reg.create();
	reg.emplace<scn::world_root_component>(root);
	const auto adopt = [&](entt::entity parent, std::vector<entt::entity> children) {
		for (const entt::entity child : children) reg.emplace<scn::parent_component>(child, scn::parent_component{ parent });
		reg.emplace<scn::children_component>(parent, scn::children_component{ std::move(children) });
	};
	adopt(root, { first, last });
	adopt(first, { second });
	adopt(second, { grandchild });
	BOOST_REQUIRE(reg.valid(outside));

	std::vector<std::uint32_t> places;
	bool with_text = false;
	const auto editor = std::make_shared<packet_editor>();
	editor->edit = [&](rnd::frame_context&, rnd::render_packet_t& packet) {
		places.clear();
		for (const rnd::draw_call_t& draw : packet.opaque_draws) places.push_back(draw.hierarchy_order);
		if (!with_text) return;
		// What text will add: a draw of `first` itself, whose key puts it before every other.
		const auto panel = std::ranges::find(packet.opaque_draws, 6u, &rnd::draw_call_t::indices_count);
		BOOST_REQUIRE(panel != packet.opaque_draws.end());
		rnd::draw_call_t text = *panel;
		text.indices_count = 36;
		text.sort_key = 0;
		text.hierarchy_order += rnd::hierarchy_place::text;
		packet.opaque_draws.insert(packet.opaque_draws.begin(), text);
	};
	fx.storage.require<rnd::frame_assembler>().add_extractor(editor);
	fx.capture_frame();
	BOOST_REQUIRE_EQUAL(places.size(), 4u);
	BOOST_TEST(std::ranges::count(places, rnd::hierarchy_place::after_tree) == 4);

	rnd::compiled_pipeline pipeline = default_pipeline_with_mode(fx, "depth_only");
	const auto screen = std::ranges::find(pipeline.passes, "opaque_screen", &rnd::compiled_pipeline_pass::name);
	BOOST_REQUIRE(screen != pipeline.passes.end());
	BOOST_REQUIRE(screen->pass.filter.has_value());
	screen->pass.filter->queue = rnd::pass_filter_queue::all;
	screen->pass.filter->sort = rnd::pass_sort_mode::hierarchy;
	BOOST_TEST(fx.storage.require<rnd::render_system>().set_pipeline(pipeline).empty());

	const recorded_frame frame = fx.capture_frame();
	std::vector<unsigned int> drawn;
	for (const recorded_draw& draw : pass_named(frame, "opaque_screen").draws) drawn.push_back(draw.index_count);
	std::vector<unsigned int> expected{ 6, 12, 18, 24, 30 };
	BOOST_TEST(drawn == expected, boost::test_tools::per_element());
	// The root is the first node; each node has its own run of places, the entity outside the tree the last one.
	std::ranges::sort(places);
	const std::uint32_t per_node = rnd::hierarchy_place::per_node;
	const std::vector<std::uint32_t> expected_places{ 1 * per_node, 2 * per_node, 4 * per_node, rnd::hierarchy_place::after_tree };
	BOOST_TEST(places == expected_places, boost::test_tools::per_element());

	// The second draw of a node goes after its first and before the next node, whatever its key.
	with_text = true;
	const recorded_frame labelled = fx.capture_frame();
	drawn.clear();
	for (const recorded_draw& draw : pass_named(labelled, "opaque_screen").draws) drawn.push_back(draw.index_count);
	expected.insert(expected.begin() + 1, 36);
	BOOST_TEST(drawn == expected, boost::test_tools::per_element());
}

// engine://pipelines/ui.pipeline.desc (#1624): one pass of the shaders that declare `ui`, by the order of the nodes, without a depth.
BOOST_AUTO_TEST_CASE(TheUiPipeline_DrawsTheDeclaredShadersPremultipliedByHierarchy)
{
	pipeline_call_fixture fx;
	auto& rs = fx.storage.require<res::resource_system>();
	auto& render = fx.storage.require<rnd::render_system>();
	const auto handle = rs.require_sync<rnd::pipeline_desc>(rs.engine_file("pipelines/ui.pipeline.desc"));
	BOOST_REQUIRE(handle.get_sync());
	const rnd::compiled_pipeline pipeline = rnd::compile_pipeline(rs, fx.storage.require<desc::desc_system>(), handle);
	for (const rnd::pipeline_problem& problem : pipeline.problems) BOOST_ERROR(problem.json_pointer << ": " << problem.message);
	BOOST_TEST(render.set_pipeline(pipeline).empty());

	BOOST_REQUIRE(rs.store(res::tag::make("shaders/__with_ui__.shader.desc"), test_util::to_bytes(std::string{
		R"({"__type":"shader_desc","__version":1,"vertex":"res://shaders/scene.vert","fragment":"res://shaders/scene.frag",)"
		R"("passes":{"ui":{"defines":["UI_MODE_1624"]}}})" })));
	auto& world = fx.add_world("hud");
	const res::tag target{ res::tag::memory, "fixture/hud" };
	fx.add_camera(world, 0, k_vp, target);
	const auto node = [&](std::size_t indices, scn::pass_queue queue, std::string_view shader) {
		const std::string name = "ui" + std::to_string(indices);
		return fx.add_mesh(world, name, k_box_geom, k_box_vertices, indices, fx.make_material(name, queue, shader), { 0.f, 0.f, -5.f });
	};
	const entt::entity above = node(6, scn::pass_queue::OPAQUE, "shaders/__with_ui__.shader.desc");
	const entt::entity below = node(12, scn::pass_queue::TRANSPARENT, "shaders/__with_ui__.shader.desc");
	const entt::entity not_ui = node(18, scn::pass_queue::OPAQUE, "shaders/scene.shader.desc");
	auto& reg = world.state();
	const entt::entity root = reg.create();
	reg.emplace<scn::world_root_component>(root);
	std::vector<entt::entity> children{ below, not_ui, above };
	for (const entt::entity child : children) reg.emplace<scn::parent_component>(child, scn::parent_component{ root });
	reg.emplace<scn::children_component>(root, scn::children_component{ std::move(children) });

	const recorded_frame frame = fx.capture_frame();
	BOOST_TEST(pass_names(frame) == std::vector<std::string>{ "ui" }, boost::test_tools::per_element());
	const recorded_pass& pass = pass_named(frame, "ui");
	BOOST_TEST(!pass.depth.has_value());
	BOOST_REQUIRE_EQUAL(pass.colors.size(), 1u);
	BOOST_TEST((pass.colors[0].load == drv::load_op::clear));
	BOOST_TEST((pass.colors[0].clear_color == glm::vec4{ 0.f }));
	BOOST_REQUIRE_EQUAL(pass.draws.size(), 2u);
	BOOST_TEST(pass.draws[0].index_count == 12u);
	BOOST_TEST(pass.draws[1].index_count == 6u);
	for (const recorded_draw& draw : pass.draws) {
		BOOST_TEST(has_define(draw.pipeline.shader, "UI_MODE_1624"));
		BOOST_TEST(!draw.pipeline.depth.enabled);
		BOOST_REQUIRE_EQUAL(draw.pipeline.blend.size(), 1u);
		BOOST_TEST(draw.pipeline.blend[0].enabled);
		BOOST_TEST((draw.pipeline.blend[0].src_factor == drv::blend_state::factor::ONE));
		BOOST_TEST((draw.pipeline.blend[0].dst_factor == drv::blend_state::factor::ONE_MINUS_SRC_ALPHA));
	}
	const auto problems = render.shader_problems();
	BOOST_TEST(std::ranges::count(problems, rnd::k_no_pass_mode_code, &rnd::shader_problem::code) == 1);
}

// #1623: what one node draws in one place keeps the packet's order: a MIX mesh in both queues, the opaque part first.
BOOST_AUTO_TEST_CASE(SortHierarchy_DrawsBothPartsOfAMixMeshInTheOrderOfTheQueues)
{
	pipeline_call_fixture fx;
	auto& world = fx.add_world("mix");
	fx.add_camera(world, 0, k_vp);
	const auto mix = fx.make_material("mix", scn::pass_queue::MIX, "shaders/mix_opaque_trans_scene.shader.desc");
	auto& reg = world.state();
	const entt::entity root = reg.create();
	reg.emplace<scn::world_root_component>(root);
	std::vector<entt::entity> children;
	for (const std::size_t indices : { 6, 12 }) {
		children.push_back(fx.add_mesh(world, "m", k_box_geom, k_box_vertices, indices, mix, { 0.f, 0.f, -6.f }));
	}
	reg.emplace<scn::children_component>(root, scn::children_component{ children });

	rnd::compiled_pipeline pipeline = default_pipeline_with_mode(fx, "depth_only");
	const auto screen = std::ranges::find(pipeline.passes, "opaque_screen", &rnd::compiled_pipeline_pass::name);
	BOOST_REQUIRE(screen != pipeline.passes.end());
	screen->pass.filter->queue = rnd::pass_filter_queue::all;
	screen->pass.filter->sort = rnd::pass_sort_mode::hierarchy;
	BOOST_TEST(fx.storage.require<rnd::render_system>().set_pipeline(pipeline).empty());

	const recorded_frame frame = fx.capture_frame();
	std::vector<std::pair<unsigned int, bool>> drawn;
	for (const recorded_draw& draw : pass_named(frame, "opaque_screen").draws) {
		drawn.emplace_back(draw.index_count, std::ranges::find(draw.pipeline.shader.defines, "OPAQUE") != draw.pipeline.shader.defines.end());
	}
	const std::vector<std::pair<unsigned int, bool>> expected{ { 6, true }, { 6, false }, { 12, true }, { 12, false } };
	BOOST_CHECK(drawn == expected);
}

// Draws of one place (a line of text over several atlas pages) keep the order they were added in.
BOOST_AUTO_TEST_CASE(SortHierarchy_KeepsTheOrderOfDrawsOfOnePlace)
{
	pipeline_call_fixture fx;
	auto& world = fx.add_world("one_place");
	fx.add_camera(world, 0, k_vp);
	fx.add_mesh(world, "box", k_box_geom, k_box_vertices, 6,
		fx.make_material("page", scn::pass_queue::OPAQUE, "shaders/scene.shader.desc"), { 0.f, 0.f, -6.f });
	const auto editor = std::make_shared<packet_editor>();
	editor->edit = [](rnd::frame_context&, rnd::render_packet_t& packet) {
		rnd::draw_call_t draw = packet.opaque_draws.at(0);
		packet.opaque_draws.clear();
		// More than the 16 elements up to which std::sort is an insertion sort, which would keep the order by itself.
		for (std::uint32_t i = 0; i < 36; ++i) {
			draw.hierarchy_order = i < 18 ? 1u : 0u;
			draw.ind_begin = i;
			draw.indices_count = 1;
			packet.opaque_draws.push_back(draw);
		}
	};
	fx.storage.require<rnd::frame_assembler>().add_extractor(editor);
	rnd::compiled_pipeline pipeline = default_pipeline_with_mode(fx, "depth_only");
	const auto screen = std::ranges::find(pipeline.passes, "opaque_screen", &rnd::compiled_pipeline_pass::name);
	BOOST_REQUIRE(screen != pipeline.passes.end());
	screen->pass.filter->sort = rnd::pass_sort_mode::hierarchy;
	BOOST_TEST(fx.storage.require<rnd::render_system>().set_pipeline(pipeline).empty());

	const recorded_frame frame = fx.capture_frame();
	std::vector<unsigned int> drawn;
	for (const recorded_draw& draw : pass_named(frame, "opaque_screen").draws) drawn.push_back(draw.base_index);
	std::vector<unsigned int> expected;
	for (unsigned int i = 18; i < 36; ++i) expected.push_back(i);
	for (unsigned int i = 0; i < 18; ++i) expected.push_back(i);
	BOOST_TEST(drawn == expected, boost::test_tools::per_element());
}

namespace
{
	void set_screen_filter(pipeline_call_fixture& fx, const std::function<void(rnd::pass_filter_desc&)>& change)
	{
		rnd::compiled_pipeline pipeline = default_pipeline_with_mode(fx, "depth_only");
		const auto screen = std::ranges::find(pipeline.passes, "opaque_screen", &rnd::compiled_pipeline_pass::name);
		BOOST_REQUIRE(screen != pipeline.passes.end());
		BOOST_REQUIRE(screen->pass.filter.has_value());
		change(*screen->pass.filter);
		BOOST_TEST(fx.storage.require<rnd::render_system>().set_pipeline(pipeline).empty());
	}

	std::vector<unsigned int> index_counts(const recorded_pass& pass)
	{
		std::vector<unsigned int> out;
		for (const recorded_draw& draw : pass.draws) out.push_back(draw.index_count);
		return out;
	}
}

// #1623: by depth over both queues, whatever the materials; the index count names the mesh.
BOOST_AUTO_TEST_CASE(DepthSorts_OrderBothQueuesByDistance)
{
	pipeline_call_fixture fx;
	auto& world = fx.add_world("depth");
	fx.add_camera(world, 0, k_vp);
	const auto opaque = fx.make_material("opaque", scn::pass_queue::OPAQUE, "shaders/scene.shader.desc");
	const auto other = fx.make_material("other", scn::pass_queue::OPAQUE, "shaders/mix_opaque_trans_scene.shader.desc");
	const auto blended = fx.make_material("blended", scn::pass_queue::TRANSPARENT, "shaders/mix_opaque_trans_scene.shader.desc");
	fx.add_mesh(world, "far", k_box_geom, k_box_vertices, 24, opaque, { 0.f, 0.f, -40.f });
	fx.add_mesh(world, "near", k_box_geom, k_box_vertices, 6, opaque, { 0.f, 0.f, -2.f });
	fx.add_mesh(world, "third", k_box_geom, k_box_vertices, 18, other, { 0.f, 0.f, -20.f });
	fx.add_mesh(world, "second", k_box_geom, k_box_vertices, 12, blended, { 0.f, 0.f, -8.f });

	std::vector<unsigned int> expected{ 6, 12, 18, 24 };
	for (const rnd::pass_sort_mode sort : { rnd::pass_sort_mode::front_to_back, rnd::pass_sort_mode::back_to_front }) {
		set_screen_filter(fx, [&](rnd::pass_filter_desc& filter) {
			filter.queue = rnd::pass_filter_queue::all;
			filter.sort = sort;
		});
		BOOST_TEST(index_counts(pass_named(fx.capture_frame(), "opaque_screen")) == expected, boost::test_tools::per_element());
		std::ranges::reverse(expected);
	}
}

// #1623: a pass draws the entities on one of its layers; one without spatial_layers is on layer 0, "all" takes one on none.
BOOST_AUTO_TEST_CASE(LayersOfAPass_FilterTheDraws)
{
	pipeline_call_fixture fx;
	auto& world = fx.add_world("layers");
	fx.add_camera(world, 0, k_vp);
	const auto material = fx.make_material("opaque", scn::pass_queue::OPAQUE, "shaders/scene.shader.desc");
	const auto mesh = [&](std::size_t indices) {
		return fx.add_mesh(world, "m" + std::to_string(indices), k_box_geom, k_box_vertices, indices, material, { 0.f, 0.f, -6.f });
	};
	mesh(6);
	auto& reg = world.state();
	reg.emplace<scn::spatial_layers>(mesh(12), scn::spatial_layers{ scn::spatial_mask::from_raw(1u << 5) });
	reg.emplace<scn::spatial_layers>(mesh(18), scn::spatial_layers{ scn::spatial_mask::from_raw((1u << 5) | (1u << 31)) });
	reg.emplace<scn::spatial_layers>(mesh(24), scn::spatial_layers{ scn::spatial_mask::from_raw(0u) });

	const auto drawn_with = [&](const char* layers) {
		set_screen_filter(fx, [&](rnd::pass_filter_desc& filter) { filter.layers = layers; });
		std::vector<unsigned int> drawn = index_counts(pass_named(fx.capture_frame(), "opaque_screen"));
		std::ranges::sort(drawn);
		return drawn;
	};
	BOOST_TEST((drawn_with("all") == std::vector<unsigned int>{ 6, 12, 18, 24 }));
	BOOST_TEST((drawn_with("0") == std::vector<unsigned int>{ 6 }));
	BOOST_TEST((drawn_with("5") == std::vector<unsigned int>{ 12, 18 }));
	BOOST_TEST((drawn_with("0,31") == std::vector<unsigned int>{ 6, 18 }));
	BOOST_TEST(drawn_with("7").empty());
}

// #1623: a draw needs one layer that the entity, the camera's mask and the pass all have.
BOOST_AUTO_TEST_CASE(CullMaskOfACamera_AndLayersOfAPass_MustShareALayerOfTheDraw)
{
	pipeline_call_fixture fx;
	auto& world = fx.add_world("cull_mask");
	fx.add_camera(world, 0, k_vp);
	auto& reg = world.state();
	const entt::entity camera = reg.view<scn::camera_component>().front();
	const entt::entity mesh = fx.add_mesh(world, "box", k_box_geom, k_box_vertices, k_box_indices,
		fx.make_material("opaque", scn::pass_queue::OPAQUE, "shaders/scene.shader.desc"), { 0.f, 0.f, -6.f });
	reg.emplace<scn::spatial_layers>(mesh, scn::spatial_layers{ scn::spatial_mask::from_raw((1u << 0) | (1u << 5)) });
	reg.emplace<scn::camera_pipeline>(camera).cull_mask = scn::spatial_mask::from_raw(1u << 0);

	const auto drawn_with = [&](const char* layers) {
		set_screen_filter(fx, [&](rnd::pass_filter_desc& filter) { filter.layers = layers; });
		return pass_named(fx.capture_frame(), "opaque_screen").draws.size();
	};
	BOOST_TEST(drawn_with("5") == 0u);
	BOOST_TEST(drawn_with("0") == 1u);
	reg.get<scn::camera_pipeline>(camera).cull_mask = scn::spatial_mask::all();
	BOOST_TEST(drawn_with("5") == 1u);
}

// #1623: what a camera does not draw is not in its packet at all, and takes no parameters and no geometry there.
BOOST_AUTO_TEST_CASE(TwoCamerasOfOneWorld_ExtractTheLayersOfTheirOwnMasks)
{
	pipeline_call_fixture fx;
	auto& world = fx.add_world("two_masks");
	auto& reg = world.state();
	fx.add_camera(world, 0, k_vp);
	fx.add_camera(world, 1, k_vp);
	for (auto [entity, camera] : reg.view<scn::camera_component>().each()) {
		reg.emplace<scn::camera_pipeline>(entity).cull_mask =
			camera.layer == 0 ? scn::spatial_mask::all() : scn::spatial_mask::from_raw(1u << 0);
	}
	fx.add_skybox(world);
	const auto material = fx.make_material("opaque", scn::pass_queue::OPAQUE, "shaders/scene.shader.desc");
	const auto mesh = [&](std::size_t indices, const char* geometry) {
		return fx.add_mesh(world, "m" + std::to_string(indices), res::tag::make(geometry), k_box_vertices, indices, material,
			{ 0.f, 0.f, -6.f });
	};
	mesh(6, "shapes/box.geom.desc");
	const entt::entity on_layer_5 = mesh(12, "shapes/sphere.geom.desc");
	reg.emplace<scn::spatial_layers>(on_layer_5, scn::spatial_layers{ scn::spatial_mask::from_raw(1u << 5) });
	auto& own_params = reg.emplace<scn::material_params_override>(on_layer_5);
	own_params.block = rnd::shared_phong_block();
	own_params.mask = 1u;
	reg.emplace<scn::spatial_layers>(mesh(18, "shapes/box.geom.desc"), scn::spatial_layers{ scn::spatial_mask::from_raw(0u) });

	std::size_t packets = 0;
	const auto editor = std::make_shared<packet_editor>();
	editor->edit = [&](rnd::frame_context&, rnd::render_packet_t& packet) {
		++packets;
		std::vector<unsigned int> counts;
		for (const rnd::draw_call_t& draw : packet.opaque_draws) counts.push_back(draw.indices_count);
		std::ranges::sort(counts);
		const bool all = packet.camera.render_priority == 0;
		BOOST_TEST_CONTEXT("camera " << packet.camera.render_priority) {
			BOOST_TEST((counts == (all ? std::vector<unsigned int>{ 6, 12, 18 } : std::vector<unsigned int>{ 6 })));
			BOOST_TEST(packet.params.size() == (all ? 1u : 0u));
			BOOST_TEST(packet.geometries.size() == (all ? 2u : 1u));
			BOOST_TEST(packet.skybox_material.has_value());
		}
	};
	fx.storage.require<rnd::frame_assembler>().add_extractor(editor);
	fx.capture_frame();
	// Two cameras in each of the warm-up frames and the recorded one.
	BOOST_TEST(packets == 6u);
}

// #2042: a view of a linear pipeline reads the colours of materials, objects, lights and clears decoded; the view beside it, of
// the default pipeline, reads the same ones as they are. `view.color` holds the encoded picture, so its clear stays. In
// textures and as two layers of the window, in either order.
static void check_linear_view_beside_a_display_one(bool in_window, bool linear_first)
{
	pipeline_call_fixture fx;
	auto& rs = fx.storage.require<res::resource_system>();
	const res::tag tag = res::tag::make("pipelines/__linear__.pipeline.desc");
	BOOST_REQUIRE(rs.store(tag, test_util::to_bytes(std::string{ R"({"__type":"pipeline_desc","__version":1,"color":"linear",
		"targets":{"lit":{"format":"RGBA16F","size":"view"}},"passes":[
		{"__type":"pass_desc","__version":1,"name":"lit","primitive":"draw","filter":{"queue":"opaque"},"shader":{"source":"material"},
			"targets":{"color":[{"name":"lit","load":"clear","clear_value":[0.5,0.5,0.5,0.5]}]}},
		{"__type":"pass_desc","__version":1,"name":"out","primitive":"clear",
			"targets":{"color":[{"name":"view.color","load":"clear","clear_value":[0.5,0.5,0.5,0.5]}]}}]})" })));
	const res::tag material{ "memory://fixture_materials/half.desc" };
	{
		scn::material_desc half;
		half.queue = scn::pass_queue::OPAQUE;
		half.shader = rs.require<rnd::shader_desc>(res::tag::make("shaders/scene.shader.desc"));
		half.set_uniform("albedo", boost::json::array{ 0.5f, 0.5f, 0.5f, 0.5f });
		rs.pin_resource(material, std::move(half));
	}
	const auto add_view = [&](const char* name, int layer) -> scn::world_context& {
		auto& world = fx.add_world(name);
		fx.add_camera(world, layer, k_vp, in_window ? res::tag{} : res::tag{ res::tag::memory, std::string{ "fixture/" } + name },
			layer == 0 ? scn::camera_clear::all : scn::camera_clear::depth);
		auto& reg = world.state();
		const entt::entity box = fx.add_mesh(world, "box", k_box_geom, k_box_vertices, k_box_indices, rs.require<scn::material_desc>(material), { 0.f, 0.f, -6.f });
		auto& own = reg.emplace<scn::material_params_override>(box);
		own.block = rnd::shared_phong_block();
		own.mask = 0b10u;
		own.values[1] = glm::vec4{ 0.5f };
		reg.emplace<scn::directional_light>(reg.create(), scn::directional_light{ .direction = { 0.f, 0.f, -1.f, 0.f },
			.diffuse = glm::vec4{ 0.5f }, .ambient = glm::vec4{ 0.f }, .specular = glm::vec4{ 0.f } });
		return world;
	};
	add_view("display", linear_first ? 1 : 0);
	auto& linear = add_view("linear", linear_first ? 0 : 1);
	linear.state().emplace<scn::camera_pipeline>(linear.state().view<scn::camera_component>().front()).pipeline = tag;
	for (int i = 0; i < 12; ++i) {
		test_util::pump(fx.tasks);
		BOOST_REQUIRE_EQUAL(fx.run_frames(1), 1);
	}
	drv::null::driver& driver = fx.call_recorder().inner();
	driver.record_bindings(true);
	const recorded_frame frame = fx.capture_frame();

	const auto is = [](const glm::vec4& found, float expected) {
		return std::abs(found.x - expected) < 1e-3f && std::abs(found.y - expected) < 1e-3f && std::abs(found.z - expected) < 1e-3f && found.w == 0.5f;
	};
	constexpr float decoded = 0.21404f;
	BOOST_TEST(is(pass_named(frame, "lit").colors.at(0).clear_color, decoded));
	BOOST_TEST(is(pass_named(frame, "out").colors.at(0).clear_color, 0.5f));

	const auto read = [&](const drv::null::driver::bind_record& bind, std::size_t entry, std::size_t from) {
		glm::vec4 value{ -1.f };
		const drv::bind_group_desc* group = driver.group_info(bind.group);
		BOOST_REQUIRE(group);
		const drv::binding_res& res = group->entries[entry];
		const auto* bytes = driver.buffer_bytes(res.buffer, bind.frame_slot);
		const std::size_t at = res.offset + (bind.dynamic_offsets.empty() ? 0 : bind.dynamic_offsets[0]) + from;
		BOOST_REQUIRE(bytes);
		BOOST_REQUIRE(at + sizeof(value) <= bytes->size());
		std::memcpy(&value, bytes->data() + at, sizeof(value));
		return value;
	};
	const auto& log = driver.bind_log();
	BOOST_REQUIRE(!log.empty());
	std::vector<drv::null::driver::bind_record> of_set[drv::max_bind_sets];
	for (const auto& bind : log) {
		if (bind.frame == log.back().frame) of_set[bind.set].push_back(bind);
	}
	for (const std::uint32_t set : { drv::frame_set, drv::material_set, drv::object_set }) BOOST_REQUIRE(!of_set[set].empty());
	const auto of_view = [&](std::uint32_t set, bool of_linear) -> const drv::null::driver::bind_record& {
		return of_linear == linear_first ? of_set[set].front() : of_set[set].back();
	};
	const auto& shown = of_view(drv::material_set, false);
	const auto& lit = of_view(drv::material_set, true);
	BOOST_TEST(is(read(shown, 0, 0), 0.5f));
	BOOST_TEST(is(read(lit, 0, 0), decoded));
	BOOST_TEST(!driver.group_info(shown.group)->entries[1].decode_srgb);
	BOOST_TEST(driver.group_info(lit.group)->entries[1].decode_srgb);
	BOOST_TEST(!driver.group_info(lit.group)->entries[3].decode_srgb);
	constexpr std::size_t own_emissive = offsetof(rnd::object_data, params) + sizeof(glm::vec4);
	BOOST_TEST(is(read(of_view(drv::object_set, false), 0, own_emissive), 0.5f));
	BOOST_TEST(is(read(of_view(drv::object_set, true), 0, own_emissive), decoded));
	// The buffer of the lights holds those of the view drawn last.
	BOOST_TEST(is(read(of_set[drv::frame_set].back(), rnd::bindings::lights_slot, offsetof(rnd::lights_params::directional_light, diffuse)),
		linear_first ? 0.5f : decoded));
}

BOOST_AUTO_TEST_CASE(AViewOfALinearPipeline_ReadsItsColoursDecoded_AndTheViewBesideItDoesNot)
{
	for (const bool in_window : { false, true }) {
		for (const bool linear_first : { false, true }) {
			BOOST_TEST_CONTEXT((in_window ? "layers of the window" : "textures") << (linear_first ? ", the linear one first" : ", the linear one last")) {
				check_linear_view_beside_a_display_one(in_window, linear_first);
			}
		}
	}
}

// #2042: "color" of a sampler decides how a linear view reads its texture, the sky's cubemap too.
BOOST_AUTO_TEST_CASE(TheColorOfASampler_ReachesTheBindingsOfALinearView)
{
	for (const bool data : { false, true }) {
		BOOST_TEST_CONTEXT((data ? "declared as data" : "declared as nothing")) {
			pipeline_call_fixture fx;
			auto& rs = fx.storage.require<res::resource_system>();
			const auto store = [&](std::string_view file, const std::string& text) {
				BOOST_REQUIRE(rs.store(res::tag::make(file), test_util::to_bytes(text)));
			};
			const std::string color = data ? R"(,"color":false)" : "";
			store("pipelines/__linear_sky__.pipeline.desc", R"({"__type":"pipeline_desc","__version":1,"color":"linear",
				"targets":{"lit":{"format":"RGBA16F","size":"view"}},"passes":[
				{"__type":"pass_desc","__version":1,"name":"lit","primitive":"draw","filter":{"queue":"opaque"},"shader":{"source":"material"},
					"targets":{"color":[{"name":"lit","load":"clear"}]}},
				{"__type":"pass_desc","__version":1,"name":"sky","primitive":"draw","filter":{"queue":"sky"},"shader":{"source":"material"},
					"targets":{"color":[{"name":"lit","load":"load"}]}}]})");
			store("shaders/__data__.shader.desc", R"({"__type":"shader_desc","__version":1,"vertex":"res://shaders/scene.vert",
				"fragment":"res://shaders/scene.frag","samplers":[{"slot":0,"name":"map")" + color + "}]}");
			store("shaders/__data_sky__.shader.desc", R"({"__type":"shader_desc","__version":1,"vertex":"res://shaders/sky.vert",
				"fragment":"res://shaders/sky.frag","samplers":[{"slot":0,"name":"sky","type":"cube")" + color + "}]}");
			store("materials/__data_sky__.desc", R"({"__type":"material_desc","__version":3,"shader":"res://shaders/__data_sky__.shader.desc",
				"samplers":["res://skybox/sky_texture_cubemap.desc"]})");
			auto& world = fx.add_world("sky");
			fx.add_camera(world, 0, k_vp);
			auto& reg = world.state();
			reg.emplace<scn::camera_pipeline>(reg.view<scn::camera_component>().front()).pipeline = res::tag::make("pipelines/__linear_sky__.pipeline.desc");
			fx.add_mesh(world, "box", k_box_geom, k_box_vertices, k_box_indices,
				fx.make_material("data", scn::pass_queue::OPAQUE, "shaders/__data__.shader.desc"), { 0.f, 0.f, -6.f });
			reg.get<scn::material_desc_component>(fx.add_skybox(world)).mlt_desc = rs.require<scn::material_desc>(res::tag::make("materials/__data_sky__.desc"));
			for (int i = 0; i < 12; ++i) {
				test_util::pump(fx.tasks);
				BOOST_REQUIRE_EQUAL(fx.run_frames(1), 1);
			}
			drv::null::driver& driver = fx.call_recorder().inner();
			driver.record_bindings(true);
			BOOST_REQUIRE_EQUAL(pass_named(fx.capture_frame(), "sky").draws.size(), 1u);

			const drv::bind_group_desc* sky = nullptr;
			const drv::bind_group_desc* box = nullptr;
			for (const auto& bind : driver.bind_log()) {
				if (bind.frame != driver.bind_log().back().frame) continue;
				if (bind.set == drv::pass_set) sky = driver.group_info(bind.group);
				if (bind.set == drv::material_set) box = driver.group_info(bind.group);
			}
			BOOST_REQUIRE(sky);
			BOOST_REQUIRE(box);
			BOOST_TEST(sky->entries[0].decode_srgb == !data);
			BOOST_TEST(box->entries[1].decode_srgb == !data);
			BOOST_TEST(box->entries[2].decode_srgb);
		}
	}
}

// #2042: the engine's linear pipeline draws the scene into a target of its own and lays the encoded picture over the view by
// its alpha. A view of the window gets the depth of the scene too: debug lines and the passes of modules test it.
BOOST_AUTO_TEST_CASE(TheLinearPipeline_DrawsTheSceneApart_AndEncodesItIntoTheView)
{
	pipeline_call_fixture fx;
	const res::tag tag = fx.storage.require<res::resource_system>().engine_file("pipelines/linear.pipeline.desc");
	const res::tag target{ res::tag::memory, "fixture/linear" };
	int layer = 0;
	for (const char* name : { "window", "texture" }) {
		auto& world = fx.add_world(name);
		fx.add_camera(world, layer, k_vp, layer == 0 ? res::tag{} : target);
		world.state().emplace<scn::camera_pipeline>(world.state().view<scn::camera_component>().front()).pipeline = tag;
		populate_full_scene(fx, world);
		++layer;
	}
	for (int i = 0; i < 12; ++i) {
		test_util::pump(fx.tasks);
		BOOST_REQUIRE_EQUAL(fx.run_frames(1), 1);
	}
	const recorded_frame frame = fx.capture_frame();
	BOOST_TEST(pass_names(frame) == (std::vector<std::string>{
		"opaque", "sky", "transparent", "compose", "tonemap_screen", "debug_screen",
		"opaque", "sky", "transparent", "compose", "tonemap_texture", "debug_texture" }), boost::test_tools::per_element());

	const recorded_pass& opaque = pass_named(frame, "opaque");
	BOOST_REQUIRE_EQUAL(opaque.colors.size(), 1u);
	BOOST_TEST((opaque.colors[0].format == drv::texture_format::RGBA16F));
	BOOST_TEST((opaque.colors[0].load == drv::load_op::clear));
	BOOST_TEST((opaque.colors[0].clear_color == glm::vec4{ 0.f }));
	BOOST_CHECK(pass_named(frame, "compose").colors.at(0).target == opaque.colors[0].target);
	// No prepass a shader that moves its vertices would have to repeat: the pass clears the depth and writes it.
	BOOST_REQUIRE(opaque.depth.has_value());
	BOOST_TEST((opaque.depth->load == drv::load_op::clear));
	BOOST_REQUIRE(!opaque.draws.empty());
	BOOST_TEST(opaque.draws[0].pipeline.depth.write_mask);

	for (const char* name : { "tonemap_screen", "tonemap_texture" }) {
		BOOST_TEST_CONTEXT(name) {
			const recorded_pass& pass = pass_named(frame, name);
			const bool window = pass.backbuffer;
			BOOST_TEST(window == (std::string_view{ name } == "tonemap_screen"));
			BOOST_REQUIRE_EQUAL(pass.draws.size(), 1u);
			const recorded_pipeline_state& state = pass.draws[0].pipeline;
			BOOST_REQUIRE_EQUAL(state.blend.size(), 1u);
			BOOST_TEST((state.blend[0].src_factor == drv::blend_state::factor::ONE));
			BOOST_TEST((state.blend[0].dst_factor == drv::blend_state::factor::ONE_MINUS_SRC_ALPHA));
			BOOST_TEST(state.depth.write_mask == window);
			BOOST_TEST(has_define(state.shader, "PASS_PARAM_curve 0"));
			BOOST_TEST(std::ranges::any_of(state.shader.defines, [](const std::string& define) {
				return define.starts_with("PASS_PARAM_write_depth");
			}) == window);
			if (!window) BOOST_CHECK(pass.colors.at(0).target == target);
		}
	}
}

namespace
{
	// Binds what a draw of the view's first object would read, in a pass of its own.
	void bind_first_object(const rnd::render_packet_t& packet, rnd::render_context& context, drv::driver_interface& driver,
		const drv::render_pass_desc& pass)
	{
		rnd::global_params view;
		view.view = packet.camera.view_matrix;
		view.projection = packet.camera.projection_matrix;
		context.write_view(view);
		driver.begin_render_pass(pass);
		context.bind_frame();
		context.bind_material(packet.opaque_draws.at(0).material);
		context.bind_object(packet.opaque_object(0), res::tag::null);
		driver.end_render_pass();
	}

	class reading_pass final : public rnd::render_pass_interface
	{
	public:
		void execute(rnd::render_context& context, drv::driver_interface& driver) override
		{
			drv::render_pass_desc pass;
			pass.debug_name = "module";
			pass.backbuffer = true;
			bind_first_object(context.packets().front(), context, driver, pass);
		}
	};

	struct reading_pass_type final : rnd::pipeline_pass_type
	{
		struct pass final : rnd::pass_instance
		{
			void execute(rnd::view_context& view, drv::driver_interface& driver) override
			{
				drv::render_pass_desc desc;
				if (view.attachments(desc)) bind_first_object(view.packet(), view.renderer(), driver, desc);
			}
		};

		std::string_view name() const override { return "game.read"; }
		std::string_view params_schema() const override { return {}; }
		void validate(const boost::json::object&, std::vector<std::string>&) const override {}
		std::unique_ptr<rnd::pass_instance> create(const boost::json::object&) const override { return std::make_unique<pass>(); }
	};

	// What a pass reads of the red of the material, of the object's own emissive, of the light, and `linearView`.
	using colors_read = std::array<float, 4>;
	constexpr colors_read k_screen_colors{ 0.5f, 0.5f, 0.5f, 0.f };
	constexpr colors_read k_linear_colors{ 0.21404f, 0.21404f, 0.21404f, 1.f };

	bool same_colors(const colors_read& a, const colors_read& b)
	{
		return std::ranges::equal(a, b, [](float x, float y) { return std::abs(x - y) < 1e-3f; });
	}

	// A world whose material, object and light are all of 0.5.
	struct half_scene : pipeline_call_fixture
	{
		explicit half_scene(const res::tag& pipeline)
		{
			auto& rs = storage.require<res::resource_system>();
			const res::tag material{ "memory://fixture_materials/half.desc" };
			scn::material_desc half;
			half.queue = scn::pass_queue::OPAQUE;
			half.shader = rs.require<rnd::shader_desc>(res::tag::make("shaders/scene.shader.desc"));
			half.set_uniform("albedo", boost::json::array{ 0.5f, 0.5f, 0.5f, 1.f });
			rs.pin_resource(material, std::move(half));
			auto& world = add_world("half");
			add_camera(world, 0, k_vp);
			auto& reg = world.state();
			reg.emplace<scn::camera_pipeline>(reg.view<scn::camera_component>().front()).pipeline = pipeline;
			const entt::entity box = add_mesh(world, "box", k_box_geom, k_box_vertices, k_box_indices, rs.require<scn::material_desc>(material), { 0.f, 0.f, -6.f });
			auto& own = reg.emplace<scn::material_params_override>(box);
			own.block = rnd::shared_phong_block();
			own.mask = 0b10u;
			own.values[1] = glm::vec4{ 0.5f };
			reg.emplace<scn::directional_light>(reg.create(), scn::directional_light{ .direction = { 0.f, 0.f, -1.f, 0.f },
				.diffuse = glm::vec4{ 0.5f }, .ambient = glm::vec4{ 0.f }, .specular = glm::vec4{ 0.f } });
		}

		recorded_frame draw()
		{
			for (int i = 0; i < 12; ++i) {
				test_util::pump(tasks);
				BOOST_REQUIRE_EQUAL(run_frames(1), 1);
			}
			call_recorder().inner().record_bindings(true);
			return capture_frame();
		}

		// By the last binds of the frame: the buffers of the view and the lights hold what was written last.
		colors_read read_last()
		{
			const drv::null::driver& driver = call_recorder().inner();
			const auto x_of = [&](std::uint32_t set, std::size_t entry, std::size_t from) {
				const auto& log = driver.bind_log();
				const auto found = std::find_if(log.rbegin(), log.rend(), [set](const auto& bind) { return bind.set == set; });
				BOOST_REQUIRE(found != log.rend());
				const drv::bind_group_desc* group = driver.group_info(found->group);
				BOOST_REQUIRE(group);
				const drv::binding_res& res = group->entries[entry];
				const auto* bytes = driver.buffer_bytes(res.buffer, found->frame_slot);
				const std::size_t at = res.offset + (found->dynamic_offsets.empty() ? 0 : found->dynamic_offsets[0]) + from;
				BOOST_REQUIRE(bytes);
				BOOST_REQUIRE(at + sizeof(float) <= bytes->size());
				float value = -1.f;
				std::memcpy(&value, bytes->data() + at, sizeof(value));
				return value;
			};
			return { x_of(drv::material_set, 0, 0), x_of(drv::object_set, 0, offsetof(rnd::object_data, params) + sizeof(glm::vec4)),
				x_of(drv::frame_set, rnd::bindings::lights_slot, offsetof(rnd::lights_params::directional_light, diffuse)),
				x_of(drv::frame_set, rnd::bindings::matrices_slot, offsetof(rnd::global_params, linear_view)) };
		}
	};
}

// #2042: a pass added over the finished picture reads the colours of the screen.
BOOST_AUTO_TEST_CASE(APassAddedOverALinearView_ReadsTheColoursOfTheScreen)
{
	const res::tag linear = res::tag::make("pipelines/linear.pipeline.desc");
	half_scene fx(linear);
	fx.draw();
	BOOST_TEST(same_colors(fx.read_last(), k_linear_colors));

	auto& render = fx.storage.require<rnd::render_system>();
	const auto added = std::make_shared<reading_pass>();
	render.add_render_pass(added);
	const recorded_frame frame = fx.draw();
	render.remove_render_pass(added);
	BOOST_REQUIRE(!frame.passes.empty());
	BOOST_TEST(frame.passes.back().name == "module");
	BOOST_TEST(same_colors(fx.read_last(), k_screen_colors));
}

// #2185: a pass that knows nothing of the mirror binds the usual sets and would read what lies in the slot of the mirror.
BOOST_AUTO_TEST_CASE(AViewWhoseSkyReflects_BindsItsOwnMirror_AndAPassAfterItReadsNoReflection)
{
	pipeline_call_fixture fx;
	auto& rs = fx.storage.require<res::resource_system>();
	const auto add_view = [&](std::string_view name, int layer, const sky_color& color, float reflection) {
		auto& world = fx.add_world(name);
		fx.add_camera(world, layer, k_vp);
		fx.add_mesh(world, "box", k_box_geom, k_box_vertices, k_box_indices,
			fx.make_material(name, scn::pass_queue::OPAQUE, "shaders/pbr.shader.desc"), { 0.f, 0.f, -6.f });
		const res::tag material = store_sky(rs, name, sky_of(color));
		BOOST_REQUIRE(material.is_valid());
		world.state().get<scn::sky_component>(add_sky(world, rs, material, 0.f)).reflection = reflection;
	};
	add_view("half", 0, { 200, 0, 0 }, 0.5f);
	add_view("whole", 1, { 0, 0, 200 }, 1.f);
	add_view("none", 2, { 0, 200, 0 }, 0.f);
	for (int i = 0; i < 12; ++i) {
		test_util::pump(fx.tasks);
		BOOST_REQUIRE_EQUAL(fx.run_frames(1), 1);
	}
	const auto added = std::make_shared<reading_pass>();
	fx.storage.require<rnd::render_system>().add_render_pass(added);
	drv::null::driver& driver = fx.call_recorder().inner();
	driver.record_bindings(true);
	fx.capture_frame();

	std::set<std::uint32_t> mirrors;
	for (const auto& bind : driver.bind_log()) {
		if (bind.frame != driver.bind_log().back().frame || bind.set != drv::pass_set) continue;
		const drv::bind_group_desc* group = driver.group_info(bind.group);
		BOOST_REQUIRE(group);
		const drv::texture_handle texture = group->entries[0].texture;
		if (driver.info(texture).type == drv::TEXTURE_TYPE::TEXTURE_CUBE_MAP && driver.info(texture).data.mip_levels > 1) mirrors.insert(texture.index);
	}
	BOOST_TEST(mirrors.size() == 2u);

	const std::vector<float>& written = fx.call_recorder().sky_reflections();
	BOOST_TEST(std::ranges::count(written, 0.5f) > 0);
	BOOST_TEST(std::ranges::count(written, 1.f) > 0);
	for (std::size_t i = 0; i < written.size(); ++i) {
		if (written[i] == 0.f) continue;
		BOOST_REQUIRE(i + 1 < written.size());
		BOOST_TEST(written[i + 1] == 0.f, "a pass left its reflection behind, write " << i);
	}
	fx.storage.require<rnd::render_system>().remove_render_pass(added);
}

// #2042: which colours a pass of a linear pipeline reads is said by where it draws, for the engine's passes and a module's.
BOOST_AUTO_TEST_CASE(APassOfALinearPipeline_ReadsLinearColoursOnlyForTargetsOfThePipeline)
{
	struct last_pass { const char* name; std::string_view start; };
	constexpr last_pass kinds[]{
		{ "a draw pass", R"({"__type":"pass_desc","__version":1,"name":"last","primitive":"draw","filter":{"queue":"opaque"},"shader":{"source":"material"},)" },
		{ "a pass of the additive queue", R"({"__type":"pass_desc","__version":1,"name":"last","primitive":"draw","filter":{"queue":"additive"},"shader":{"source":"material"},)" },
		{ "a module's pass", R"({"__type":"pass_desc","__version":1,"name":"last","primitive":"game.read",)" },
	};
	constexpr std::string_view into_view = R"("targets":{"color":[{"name":"view.color","load":"load"}]}})";
	constexpr std::string_view into_target = R"("targets":{"color":[{"name":"lit","load":"load"}]}})";
	for (const last_pass& last : kinds) {
		for (const bool shows : { false, true }) {
			BOOST_TEST_CONTEXT(last.name << (shows ? " into view.color" : " into a target")) {
				const res::tag tag = res::tag::make("pipelines/__by_target__.pipeline.desc");
				half_scene fx(tag);
				const auto editor = std::make_shared<packet_editor>();
				editor->edit = [](rnd::frame_context&, rnd::render_packet_t& packet) { packet.additive_draws = packet.opaque_draws; };
				fx.storage.require<rnd::frame_assembler>().add_extractor(editor);
				const rnd::pass_type_registration type = fx.storage.require<rnd::render_system>().pass_registry().add(std::make_shared<reading_pass_type>());
				BOOST_REQUIRE(fx.storage.require<res::resource_system>().store(tag, test_util::to_bytes(std::format(
					R"({{"__type":"pipeline_desc","__version":1,"color":"linear","targets":{{"lit":{{"format":"RGBA16F","size":"view"}}}},"passes":[
					{{"__type":"pass_desc","__version":1,"name":"wipe","primitive":"clear","targets":{{"color":[{{"name":"view.color","load":"clear"}}]}}}},
					{{"__type":"pass_desc","__version":1,"name":"first","primitive":"draw","filter":{{"queue":"opaque"}},"shader":{{"source":"material"}},
						"targets":{{"color":[{{"name":"lit","load":"clear"}}]}}}},{}{}]}})",
					last.start, shows ? into_view : into_target))));
				const recorded_frame frame = fx.draw();
				BOOST_REQUIRE(!frame.passes.empty());
				BOOST_TEST(frame.passes.back().name == "last");
				if (last.start.find("additive") != std::string_view::npos) BOOST_TEST(frame.passes.back().draws.size() == 1u);
				BOOST_TEST(same_colors(fx.read_last(), shows ? k_screen_colors : k_linear_colors));
			}
		}
	}
}

// #2042: one view goes from linear colours to those of the screen and back; what a pass draws into beside view.color gets the
// screen's too. The module's pass writes its view itself, without a word of `linearView`.
BOOST_AUTO_TEST_CASE(TheColoursOfAView_FollowItsPasses_BackAndForth)
{
	struct last_pass { const char* name; const char* targets; bool linear; };
	const last_pass cases[]{
		{ "back in a target", R"([{"name":"lit","load":"load"}])", true },
		{ "into view.color and a target", R"([{"name":"view.color","load":"load"},{"name":"mask","load":"clear"}])", false },
	};
	for (const last_pass& last : cases) {
		BOOST_TEST_CONTEXT(last.name) {
			const res::tag tag = res::tag::make("pipelines/__back_and_forth__.pipeline.desc");
			half_scene fx(tag);
			auto& reg = fx.storage.require<scn::context_manager>().find("level", "half")->state();
			reg.get<scn::camera_component>(reg.view<scn::camera_component>().front()).color_targets.push_back(res::tag{ res::tag::memory, "fixture/half" });
			const rnd::pass_type_registration type = fx.storage.require<rnd::render_system>().pass_registry().add(std::make_shared<reading_pass_type>());
			const auto draw = [](std::string_view name, std::string_view targets) {
				return std::format(R"({{"__type":"pass_desc","__version":1,"name":"{}","primitive":"draw","filter":{{"queue":"opaque"}},
					"shader":{{"source":"material"}},"targets":{{"color":{}}}}})", name, targets);
			};
			BOOST_REQUIRE(fx.storage.require<res::resource_system>().store(tag, test_util::to_bytes(std::format(
				R"({{"__type":"pipeline_desc","__version":1,"color":"linear","targets":{{"lit":{{"format":"RGBA16F","size":"view"}},
				"mask":{{"format":"RGBA8","size":"view"}}}},"passes":[{},{},
				{{"__type":"pass_desc","__version":1,"name":"last","primitive":"game.read","when":{{"view":{{"target_is_texture":true}}}},"targets":{{"color":{}}}}}]}})",
				draw("first", R"([{"name":"lit","load":"clear"}])"), draw("shown", R"([{"name":"view.color","load":"clear"}])"), last.targets))));
			const recorded_frame frame = fx.draw();
			BOOST_REQUIRE(!frame.passes.empty());
			BOOST_TEST(frame.passes.back().name == "last");
			BOOST_TEST(same_colors(fx.read_last(), last.linear ? k_linear_colors : k_screen_colors));
		}
	}
}

// #2043: the packet of a camera holds the point and spot lights that reach what it sees, and Problems tells of those past
// the limit of the shaders.
BOOST_AUTO_TEST_CASE(ACamerasPacket_HoldsTheLightsItSees_AndAWorldWithTooManySaysSo)
{
	pipeline_call_fixture fx;
	auto& world = fx.add_world("lamps");
	auto& reg = world.state();
	fx.add_camera(world, 0, k_vp);
	const auto put = [&](auto light, float z) {
		const entt::entity e = reg.create();
		reg.emplace<scn::world_transform>(e, scn::world_transform{ glm::translate(glm::mat4{ 1.f }, glm::vec3{ 0.f, 0.f, z }) });
		reg.emplace<decltype(light)>(e, light);
		return e;
	};
	put(scn::point_light{ .range = 1.f }, -5.f);
	const entt::entity torch = put(scn::spot_light{ .range = 2.f }, -5.f);
	put(scn::point_light{ .range = 1.f }, 50.f);

	std::vector<float> ranges;
	const auto editor = std::make_shared<packet_editor>();
	editor->edit = [&](rnd::frame_context&, rnd::render_packet_t& packet) {
		ranges.clear();
		for (const auto& light : packet.lights.points) ranges.push_back(light.range);
	};
	fx.storage.require<rnd::frame_assembler>().add_extractor(editor);
	BOOST_REQUIRE_EQUAL(fx.run_frames(1), 1);
	BOOST_TEST((ranges == std::vector<float>{ 1.f, 2.f }));
	reg.emplace<scn::hidden_component>(torch);
	BOOST_REQUIRE_EQUAL(fx.run_frames(1), 1);
	BOOST_TEST((ranges == std::vector<float>{ 1.f }));

	for (int i = 0; i < rnd::lights_params::MAX_LIGHT_COUNT; ++i) put(scn::point_light{ .range = 1.f }, -5.f);
	BOOST_REQUIRE_EQUAL(fx.run_frames(1), 1);
	BOOST_TEST(ranges.size() == static_cast<std::size_t>(rnd::lights_params::MAX_LIGHT_COUNT));
	const auto* problems = reg.ctx().find<scn::view_problems>();
	BOOST_REQUIRE(problems);
	BOOST_REQUIRE_EQUAL(problems->rows.size(), 1u);
	BOOST_TEST(problems->rows[0].find("sees more than 12 point and spot lights") != std::string::npos, problems->rows[0]);
}

BOOST_AUTO_TEST_CASE(TwoCamerasOfOneWorld_GetTheLightsOfTheirOwnViews)
{
	pipeline_call_fixture fx;
	auto& world = fx.add_world("two_sides");
	auto& reg = world.state();
	fx.add_camera(world, 0, k_vp);
	fx.add_camera(world, 1, k_vp);
	for (auto [entity, camera] : reg.view<scn::camera_component>().each()) {
		if (camera.layer == 1) {
			const glm::mat4 looks_back = glm::rotate(glm::mat4{ 1.f }, glm::radians(180.f), glm::vec3{ 0.f, 1.f, 0.f });
			reg.get<scn::world_transform>(entity).world = looks_back;
			reg.get<scn::local_transform>(entity).local = looks_back;
		}
	}
	for (const float z : { -5.f, 5.f }) {
		const entt::entity lamp = reg.create();
		reg.emplace<scn::world_transform>(lamp, scn::world_transform{ glm::translate(glm::mat4{ 1.f }, glm::vec3{ 0.f, 0.f, z }) });
		reg.emplace<scn::point_light>(lamp, scn::point_light{ .range = 1.f });
	}

	std::map<int, std::vector<float>> places;
	const auto editor = std::make_shared<packet_editor>();
	editor->edit = [&](rnd::frame_context&, rnd::render_packet_t& packet) {
		auto& of_camera = places[packet.camera.render_priority];
		of_camera.clear();
		for (const auto& light : packet.lights.points) of_camera.push_back(light.position.z);
	};
	fx.storage.require<rnd::frame_assembler>().add_extractor(editor);
	BOOST_REQUIRE_EQUAL(fx.run_frames(1), 1);
	BOOST_TEST((places == std::map<int, std::vector<float>>{ { 0, { -5.f } }, { 1, { 5.f } } }));
}

// #2043: the passes that write no colour test the lit alpha too. With the lights of the view before they left holes, where the
// depth is written and the colour is cut out.
BOOST_AUTO_TEST_CASE(EveryPassOfAView_ReadsTheLightsOfItsOwnWorld)
{
	pipeline_call_fixture fx;
	auto& lamps = fx.add_world("lamps");
	auto& sunny = fx.add_world("sunny");
	const glm::ivec4 vp{ 0, 0, 256, 256 };
	fx.add_camera(lamps, 0, vp);
	fx.add_camera(sunny, 0, vp, res::tag(res::tag::memory, "__sunny_rt"));
	populate_full_scene(fx, lamps, k_no_transparent);
	populate_full_scene(fx, sunny, k_no_transparent);
	auto& reg = lamps.state();
	const entt::entity lamp = reg.create();
	reg.emplace<scn::world_transform>(lamp, scn::world_transform{ glm::translate(glm::mat4{ 1.f }, glm::vec3{ 0.f, 0.f, -5.f }) });
	reg.emplace<scn::point_light>(lamp);
	sunny.state().emplace<scn::directional_light>(sunny.state().create(), scn::directional_light{ .direction = { 0.f, -1.f, -1.f, 0.f },
		.diffuse = glm::vec4{ 1.f }, .ambient = glm::vec4{ 0.f }, .specular = glm::vec4{ 0.f }, .cast_shadows = true });

	const recorded_frame frame = fx.capture_frame();
	std::map<std::string, std::pair<int, int>> lights;
	int prepasses = 0;
	for (const recorded_pass& pass : frame.passes) {
		if (pass.name == "prepass") {
			// The view of the lamps is drawn first.
			const bool first = prepasses++ == 0;
			BOOST_TEST_CONTEXT("prepass " << prepasses) {
				BOOST_TEST(pass.point_lights == (first ? 1 : 0));
				BOOST_TEST(pass.directional_lights == (first ? 0 : 1));
			}
		} else {
			lights[pass.name] = { pass.directional_lights, pass.point_lights };
		}
	}
	BOOST_TEST(prepasses == 2);
	BOOST_REQUIRE(lights.contains("shadow_map"));
	BOOST_TEST((lights["shadow_map"] == std::pair{ 1, 0 }));
	BOOST_TEST((lights["opaque_screen"] == std::pair{ 0, 1 }));
	BOOST_TEST((lights["opaque_texture"] == std::pair{ 1, 0 }));
}

// #1676: an edit of the shader's parameters reaches the object's own value through the material cache and the timeline
// binding: the object draws it in every frame, in the block its material is drawn with then.
BOOST_AUTO_TEST_CASE(AnEditOfTheShadersParameters_KeepsTheObjectsOwnValueDrawn)
{
	pipeline_call_fixture fx;
	auto& rs = fx.storage.require<res::resource_system>();
	BOOST_REQUIRE(rs.store(res::tag::make("shaders/__glow__.frag"), test_util::to_bytes(std::string{
		"#version 450 core\n#include \"snk_common.glsl\"\n#include \"snk_material_params.glsl\"\n"
		"out vec4 fragColor;\nvoid main() { fragColor = vec4(param_glow()); }\n" })));
	const res::tag shader{ "memory://fixture_materials/live.shader.desc" };
	const auto declare = [&](std::string_view parameters) {
		BOOST_REQUIRE(rs.store_sync(shader, test_util::to_bytes(R"({"__type":"shader_desc","__version":1,"vertex":"res://shaders/scene.vert",
			"fragment":"res://shaders/__glow__.frag","parameters":)" + std::string(parameters) + "}")));
	};
	declare(R"([{"name":"glow","type":"float"}])");
	const res::tag material{ "memory://fixture_materials/live.desc" };
	{
		scn::material_desc made;
		made.shader = rs.require<rnd::shader_desc>(shader);
		rs.pin_resource(material, std::move(made));
	}
	auto& world = fx.add_world("live");
	auto& reg = world.state();
	fx.add_camera(world, 0, k_vp);
	const entt::entity box = fx.add_mesh(world, "box", k_box_geom, k_box_vertices, k_box_indices, rs.require<scn::material_desc>(material), { 0.f, 0.f, -6.f });

	scn::component_catalog catalog;
	scn::register_engine_components(catalog);
	auto timeline = std::make_shared<scn::timeline_desc>();
	timeline->duration = 1.0f;
	scn::timeline_track glow;
	glow.component = "material";
	glow.path = "/uniforms/glow";
	glow.type = scn::timeline_value_type::float_;
	glow.times = { 0.0f };
	glow.values = { 4.0f };
	timeline->tracks = { glow };
	scn::timeline_bind_context ctx;
	ctx.registry = &reg;
	ctx.root = box;
	ctx.timeline = timeline;
	ctx.catalog = &catalog;
	const auto bound = scn::bind_timeline(ctx);

	std::size_t members = 0;
	std::optional<float> drawn;
	const auto editor = std::make_shared<packet_editor>();
	editor->edit = [&](rnd::frame_context& context, rnd::render_packet_t& packet) {
		for (const rnd::draw_call_t& draw : packet.opaque_draws) {
			const rnd::material_block& block = *context.materials->get(draw.material).params_block;
			members = block.members.size();
			drawn.reset();
			const auto place = rnd::object_param_place_of(block, "glow");
			const rnd::object_params* params = packet.params_of(draw);
			if (place && params && (params->mask & (1u << place->bit)) != 0) {
				float value = 0.0f;
				std::memcpy(&value, reinterpret_cast<const std::byte*>(params->values) + place->offset, sizeof(value));
				drawn = value;
			}
		}
	};
	fx.storage.require<rnd::frame_assembler>().add_extractor(editor);
	const auto frame = [&] {
		scn::apply_timeline(*bound, ctx, 0.0f);
		test_util::pump(fx.tasks);
		BOOST_REQUIRE_EQUAL(fx.run_frames(1), 1);
	};
	for (int i = 0; i < 100 && members != 1; ++i) frame();
	BOOST_REQUIRE_EQUAL(members, 1u);
	frame();
	BOOST_TEST((drawn == 4.0f));
	BOOST_TEST(scn::bind_errors(*bound).empty());

	declare(R"([{"name":"heat","type":"vec4"},{"name":"glow","type":"float"}])");
	rs.signal_changed(shader);
	for (int i = 0; i < 100 && members != 2; ++i) {
		frame();
		BOOST_TEST((drawn == 4.0f), "frame " << i);
	}
	BOOST_REQUIRE_EQUAL(members, 2u);
	frame();
	BOOST_TEST((drawn == 4.0f));
	const auto& own = reg.get<scn::material_params_override>(box);
	BOOST_REQUIRE(own.block);
	BOOST_TEST(own.block->members.size() == 2u);
	BOOST_TEST(own.values[1].x == 4.0f);
}

// #1623: a clipped draw sets its rect cut to the view, the others the view's; one with nothing left is not drawn. Without a
// clipped draw no pipeline tests the scissor.
BOOST_AUTO_TEST_CASE(ClipRects_ScissorTheirDraws_AndNoOther)
{
	pipeline_call_fixture fx;
	auto& world = fx.add_world("clip");
	fx.add_camera(world, 0, k_vp);
	const auto material = fx.make_material("opaque", scn::pass_queue::OPAQUE, "shaders/scene.shader.desc");
	for (const std::size_t indices : { 6, 12, 18, 24 }) {
		fx.add_mesh(world, "m" + std::to_string(indices), k_box_geom, k_box_vertices, indices, material, { 0.f, 0.f, -6.f });
	}
	const auto editor = std::make_shared<packet_editor>();
	bool clip = true;
	editor->edit = [&](rnd::frame_context&, rnd::render_packet_t& packet) {
		if (!clip) return;
		const auto clip_to = [&](rnd::draw_call_t& draw, const glm::ivec4& rect) {
			rnd::per_draw_params own;
			own.clipped = 1;
			own.clip_rect = rect;
			draw.per_draw.index = static_cast<std::uint32_t>(packet.per_draw.size());
			packet.per_draw.push_back(own);
		};
		for (rnd::draw_call_t& draw : packet.opaque_draws) {
			if (draw.indices_count == 12) clip_to(draw, { 10, 20, 100, 50 });
			if (draw.indices_count == 18) clip_to(draw, { 300, -10, 100, 50 });
			if (draw.indices_count == 24) clip_to(draw, { 400, 0, 100, 50 });
		}
	};
	fx.storage.require<rnd::frame_assembler>().add_extractor(editor);

	const recorded_frame frame = fx.capture_frame();
	for (const std::string_view name : { "prepass", "opaque_screen" }) {
		BOOST_TEST_CONTEXT("pass " << name) {
			const recorded_pass& pass = pass_named(frame, name);
			BOOST_REQUIRE_EQUAL(pass.draws.size(), 3u);
			for (const recorded_draw& draw : pass.draws) {
				BOOST_REQUIRE(draw.scissor.has_value());
				const glm::ivec4 expected = draw.index_count == 12 ? glm::ivec4{ 10, 20, 100, 50 }
					: draw.index_count == 18 ? glm::ivec4{ 300, 0, 20, 40 } : k_vp;
				BOOST_TEST((*draw.scissor == expected), "a mesh of " << draw.index_count << " indices");
			}
		}
	}

	clip = false;
	const recorded_frame plain = fx.capture_frame();
	BOOST_TEST(pass_named(plain, "opaque_screen").draws.size() == 4u);
	for (const recorded_draw& draw : pass_named(plain, "opaque_screen").draws) BOOST_TEST(!draw.scissor.has_value());
}

// #1623: a clip rect moves with the view: from the corner in a target of the view's size, at the camera's offset in the window.
BOOST_AUTO_TEST_CASE(AClipRectOfAnOffsetCamera_MovesWithTheView)
{
	pipeline_call_fixture fx;
	auto& world = fx.add_world("offset_clip");
	const glm::ivec4 vp{ 8, 12, 320, 200 };
	fx.add_camera(world, 0, vp);
	fx.add_mesh(world, "box", k_box_geom, k_box_vertices, k_box_indices,
		fx.make_material("opaque", scn::pass_queue::OPAQUE, "shaders/scene.shader.desc"), { 0.f, 0.f, -6.f });
	const auto editor = std::make_shared<packet_editor>();
	editor->edit = [&](rnd::frame_context&, rnd::render_packet_t& packet) {
		rnd::per_draw_params own;
		own.clipped = 1;
		own.clip_rect = rnd::clip_rect_from_top_left({ 10, 130, 100, 50 }, vp);
		packet.per_draw.push_back(own);
		packet.opaque_draws.at(0).per_draw.index = 0;
	};
	fx.storage.require<rnd::frame_assembler>().add_extractor(editor);

	const recorded_frame frame = fx.capture_frame();
	const auto scissor_in = [&](std::string_view name) {
		const recorded_pass& pass = pass_named(frame, name);
		BOOST_REQUIRE_EQUAL(pass.draws.size(), 1u);
		BOOST_REQUIRE(pass.draws[0].scissor.has_value());
		return *pass.draws[0].scissor;
	};
	BOOST_TEST((scissor_in("prepass") == glm::ivec4{ 10, 20, 100, 50 }));
	BOOST_TEST((scissor_in("opaque_screen") == glm::ivec4{ 18, 32, 100, 50 }));
}

// The texture camera before the screen camera of one group: the views are drawn one after the other, in this order (#1621).
BOOST_AUTO_TEST_CASE(TextureThenScreenCameraInOneGroup_RecordsTheGroupsOrder)
{
	pipeline_call_fixture fx;
	auto& w0 = fx.add_world("w0");
	auto& w1 = fx.add_world("w1");

	const glm::ivec4 vp{ 0, 0, 256, 256 };
	const res::tag rt0(res::tag::memory, "__cam0_rt");
	fx.add_camera(w0, 0, vp, rt0);
	fx.add_camera(w1, 0, vp);
	populate_full_scene(fx, w0, k_no_transparent);
	populate_full_scene(fx, w1);

	const recorded_frame frame = fx.capture_frame();
	BOOST_REQUIRE(!frame.passes.empty());
	BOOST_TEST(std::ranges::any_of(frame.passes, [](const recorded_pass& p) { return p.backbuffer; }));
	BOOST_TEST(std::ranges::any_of(frame.passes, [&](const recorded_pass& p) { return !p.colors.empty() && p.colors[0].target == rt0; }));
	check_golden(frame, "texture_then_screen_one_group");
}

// The views of a group are drawn one after the other (#1621). They share the pool's targets of their size, and none reads what
// the other left: the second camera has no transparent draws, so it resolves nothing, though accum and reveal exist.
BOOST_AUTO_TEST_CASE(TwoCamerasInSamePriorityGroup_AreDrawnOneAfterTheOther)
{
	pipeline_call_fixture fx;
	auto& w0 = fx.add_world("w0");
	auto& w1 = fx.add_world("w1");
	const glm::ivec4 vp{ 0, 0, 256, 256 };
	const res::tag rt1(res::tag::memory, "__cam1_rt");
	fx.add_camera(w0, 0, vp);
	fx.add_camera(w1, 0, vp, rt1);
	populate_full_scene(fx, w0);
	populate_full_scene(fx, w1, k_no_transparent);

	const recorded_frame frame = fx.capture_frame();
	check_golden(frame, "two_cameras_one_group");
	const std::vector<std::string> expected_names{ "prepass", "opaque_screen", "sky_screen", "transparent", "compose", "debug_screen",
		"prepass", "opaque_texture", "sky_texture", "debug_texture" };
	BOOST_TEST(pass_names(frame) == expected_names, boost::test_tools::per_element());
	BOOST_REQUIRE_EQUAL(frame.passes.size(), 10u);
	BOOST_REQUIRE(frame.passes[0].depth.has_value());
	BOOST_REQUIRE(frame.passes[6].depth.has_value());
	BOOST_TEST(logical_target(frame.passes[0].depth->target.view()) == "depth");
	BOOST_CHECK(frame.passes[0].depth->target == frame.passes[6].depth->target);
	BOOST_CHECK((frame.passes[6].depth->load == drv::load_op::clear));
	for (std::size_t i = 7; i < 10; ++i) {
		BOOST_REQUIRE(!frame.passes[i].colors.empty());
		BOOST_CHECK(frame.passes[i].colors[0].target == rt1);
	}
}

// Two cameras of other sizes and offsets each keep targets of their own size from frame to frame; one shared tag was made
// again for each of them in every frame.
BOOST_AUTO_TEST_CASE(TwoCamerasOfOtherSizes_KeepTheirTargetsBetweenFrames)
{
	pipeline_call_fixture fx;
	auto& w0 = fx.add_world("w0");
	auto& w1 = fx.add_world("w1");
	fx.add_camera(w0, 0, { 0, 0, 256, 256 });
	fx.add_camera(w1, 0, { 256, 0, 128, 64 }, res::tag(res::tag::memory, "__cam1_rt"));
	populate_full_scene(fx, w0);
	populate_full_scene(fx, w1);

	const recorded_frame first = fx.capture_frame();	// with no validation error, the second camera has an offset (#1688)
	const auto& textures = fx.storage.require<rnd::render_system>().get_texture_manager();
	const std::uint64_t generation = textures.generation();
	const std::uint64_t bytes = textures.stats().bytes;
	const recorded_frame second = fx.capture_frame();
	BOOST_TEST(textures.generation() == generation);
	BOOST_TEST(textures.stats().bytes == bytes);
	BOOST_TEST(to_text(first) == to_text(second));

	std::size_t resolves = 0;
	for (const recorded_pass& pass : second.passes) {
		if (pass.name == "prepass") {
			BOOST_REQUIRE(pass.depth.has_value());
			BOOST_TEST((pass.render_area == glm::ivec4{ 0, 0, pass.depth->size.x, pass.depth->size.y }));
		}
		if (pass.name == "compose") {
			++resolves;
			BOOST_REQUIRE_EQUAL(pass.draws.size(), 1u);
			BOOST_CHECK(quad_texels(pass.draws[0]).front() == glm::vec2(0.f));
		}
	}
	BOOST_TEST(resolves == 2u);
}

// camera_clear::none keeps the picture the views before drew, its depth included. Only a view of the same rectangle of the same
// output drew that picture; after any other one, or alone in the frame, the camera's depth is cleared.
BOOST_AUTO_TEST_CASE(ACameraThatClearsNothing_KeepsOnlyTheDepthOfItsOwnPicture)
{
	struct below_case
	{
		std::string_view what;
		glm::ivec4 viewport;
		res::tag output;
		drv::load_op expected;
	};
	const below_case cases[]{
		{ "the same picture", { 0, 0, 256, 256 }, {}, drv::load_op::load },
		{ "another size", { 0, 0, 256, 128 }, {}, drv::load_op::clear },
		{ "the same size in a texture", { 0, 0, 256, 256 }, res::tag(res::tag::memory, "__below_rt"), drv::load_op::clear },
		{ "the same size beside it", { 256, 0, 256, 256 }, {}, drv::load_op::clear },
	};
	for (const below_case& c : cases) {
		BOOST_TEST_CONTEXT("below: " << c.what) {
			pipeline_call_fixture fx;
			auto& below = fx.add_world("below");
			auto& above = fx.add_world("above");
			fx.add_camera(below, 0, c.viewport, c.output);
			fx.add_camera(above, 1, { 0, 0, 256, 256 }, {}, scn::camera_clear::none);
			populate_full_scene(fx, below);
			populate_full_scene(fx, above);

			const recorded_frame frame = fx.capture_frame();
			std::vector<const recorded_pass*> prepasses;
			for (const recorded_pass& pass : frame.passes) {
				if (pass.name == "prepass") prepasses.push_back(&pass);
			}
			BOOST_REQUIRE_EQUAL(prepasses.size(), 2u);
			BOOST_REQUIRE(prepasses[1]->depth.has_value());
			BOOST_CHECK((prepasses[1]->depth->load == c.expected));
		}
	}
}

// The same between two layers of the window: the view in between takes another depth target.
BOOST_AUTO_TEST_CASE(ATextureViewBetweenTwoLayersOfTheWindow_LeavesTheLowerLayersDepth)
{
	pipeline_call_fixture fx;
	auto& below = fx.add_world("below");
	auto& between = fx.add_world("between");
	auto& above = fx.add_world("above");
	fx.add_camera(below, 0, k_vp);
	fx.add_camera(between, 1, k_vp, res::tag(res::tag::memory, "__between_rt"));
	fx.add_camera(above, 2, k_vp, {}, scn::camera_clear::none);
	for (scn::world_context* world : { &below, &between, &above }) populate_full_scene(fx, *world);

	const recorded_frame frame = fx.capture_frame();
	std::vector<const recorded_pass*> prepasses;
	for (const recorded_pass& pass : frame.passes) {
		if (pass.name == "prepass") prepasses.push_back(&pass);
	}
	BOOST_REQUIRE_EQUAL(prepasses.size(), 3u);
	for (const recorded_pass* prepass : prepasses) BOOST_REQUIRE(prepass->depth.has_value());
	BOOST_CHECK(prepasses[0]->depth->target == prepasses[2]->depth->target);
	BOOST_CHECK(prepasses[0]->depth->target != prepasses[1]->depth->target);
	BOOST_CHECK((prepasses[1]->depth->load == drv::load_op::clear));
	BOOST_CHECK((prepasses[2]->depth->load == drv::load_op::load));
}

// A depth target that cannot be made leaves its writer out, and no later pass loads it as if it were written.
BOOST_AUTO_TEST_CASE(ADepthTargetThatCannotBeMade_IsNotTakenForWritten)
{
	pipeline_call_fixture fx;
	drv::texture_header other;
	other.data.extent.width = 1;
	other.data.extent.height = 1;
	auto& textures = fx.storage.require<rnd::render_system>().get_texture_manager();
	// The names the pool would use, whichever of its places the depth gets.
	for (int place = 0; place < 8; ++place) {
		textures.generate(res::tag(res::tag::memory, std::format("__pool_{}_depth", place)), other);
	}
	auto& world = fx.add_world("no_depth");
	fx.add_camera(world, 0, k_vp, res::tag(res::tag::memory, "__no_depth_rt"));
	populate_full_scene(fx, world);

	const recorded_frame frame = fx.capture_frame();	// with no validation error
	BOOST_TEST(!frame.passes.empty());
	for (const recorded_pass& pass : frame.passes) {
		BOOST_TEST_CONTEXT("pass " << pass.name) {
			BOOST_TEST(pass.name != "prepass");
			BOOST_TEST(!pass.depth.has_value());
		}
	}
}

// The targets a camera names itself take the place of the pool's.
BOOST_AUTO_TEST_CASE(ACamerasOwnDepthAndOitTargets_AreUsedInsteadOfThePools)
{
	pipeline_call_fixture fx;
	auto& world = fx.add_world("own_targets");
	const res::tag depth(res::tag::memory, "__own_depth");
	const res::tag accum(res::tag::memory, "__own_accum");
	const res::tag reveal(res::tag::memory, "__own_reveal");
	auto& cam = fx.add_camera(world, 0, k_vp);
	cam.depth_target = depth;
	cam.tp_accum_target = accum;
	cam.tp_reveal_target = reveal;
	populate_full_scene(fx, world);

	const recorded_frame frame = fx.capture_frame();
	BOOST_REQUIRE_EQUAL(frame.passes.size(), 6u);
	BOOST_REQUIRE(frame.passes[0].depth.has_value());
	BOOST_CHECK(frame.passes[0].depth->target == depth);
	BOOST_REQUIRE_EQUAL(frame.passes[3].colors.size(), 2u);
	BOOST_CHECK(frame.passes[3].colors[0].target == accum);
	BOOST_CHECK(frame.passes[3].colors[1].target == reveal);
	const std::vector<std::string> inputs{ std::string{ accum.view() }, std::string{ reveal.view() } };
	BOOST_TEST(frame.passes[4].bound_textures == inputs, boost::test_tools::per_element());
}

BOOST_AUTO_TEST_CASE(NoSkyboxMaterial_SkipsSkyPass)
{
	pipeline_call_fixture fx;
	auto& world = fx.add_world("no_sky");
	fx.add_camera(world, 0, k_vp);
	populate_full_scene(fx, world, k_no_sky);

	const recorded_frame frame = fx.capture_frame();
	check_golden(frame, "no_sky");
	// The skybox pass skips a camera without a skybox material: no render pass begins and no sky program draws.
	const std::vector<std::string> expected_names{ "prepass", "opaque_screen", "transparent", "compose", "debug_screen" };
	BOOST_TEST(pass_names(frame) == expected_names, boost::test_tools::per_element());
	for (const recorded_pass& pass : frame.passes) {
		for (const recorded_draw& d : pass.draws) {
			BOOST_TEST(d.pipeline.shader.fragment_title != "sky{ ALPHA_TEST }.frag");
		}
	}
}

// depth: the colour of a lower layer survives, only the depth is cleared; none: both are loaded.
BOOST_AUTO_TEST_CASE(CameraClearDepthAndNone_LoadTheColourAndClearDepthOnlyForDepth)
{
	for (const scn::camera_clear clear : { scn::camera_clear::depth, scn::camera_clear::none }) {
		const bool clears_depth = clear == scn::camera_clear::depth;
		BOOST_TEST_CONTEXT("camera_clear::" << (clears_depth ? "depth" : "none")) {
			pipeline_call_fixture fx;
			auto& world = fx.add_world("clear");
			fx.add_camera(world, 0, k_vp, {}, clear);
			populate_full_scene(fx, world);

			const recorded_frame frame = fx.capture_frame();
			check_golden(frame, clears_depth ? "clear_depth" : "clear_none");
			BOOST_REQUIRE_EQUAL(frame.passes.size(), 6u);
			const drv::load_op depth_load = clears_depth ? drv::load_op::clear : drv::load_op::load;

			const recorded_pass& prepass = frame.passes[0];
			BOOST_TEST(prepass.name == "prepass");
			BOOST_REQUIRE(prepass.depth.has_value());
			// Its depth is the pool's: no view of this frame wrote it before, so it is cleared for `none` too (#1621).
			BOOST_TEST((prepass.depth->load == drv::load_op::clear));

			const recorded_pass& opaque = frame.passes[1];
			BOOST_TEST(opaque.name == "opaque_screen");
			BOOST_TEST(opaque.backbuffer);
			BOOST_TEST((opaque.render_area == k_vp));
			BOOST_REQUIRE_EQUAL(opaque.colors.size(), 1u);
			BOOST_TEST((opaque.colors[0].load == drv::load_op::load));
			BOOST_REQUIRE(opaque.depth.has_value());
			BOOST_TEST((opaque.depth->load == depth_load));
		}
	}
}

BOOST_AUTO_TEST_CASE(WireframeScreenCamera_DrawsSceneQueuesAsLinesAndFullscreenPassesFilled)
{
	pipeline_call_fixture fx;
	auto& world = fx.add_world("wireframe");
	auto& cam = fx.add_camera(world, 0, k_vp);
	cam.wireframe = true;
	populate_full_scene(fx, world);

	const recorded_frame frame = fx.capture_frame();
	check_golden(frame, "wireframe_screen");
	BOOST_REQUIRE_EQUAL(frame.passes.size(), 6u);
	for (const recorded_pass& pass : frame.passes) {
		BOOST_REQUIRE(!pass.draws.empty());
		// scene_polygon(camera) applies to the scene queues only; sky, debug lines and composition stay FILL.
		const bool scene_queue = pass.name == "prepass" || pass.name == "opaque_screen" || pass.name == "transparent";
		const drv::polygon_mode expected = scene_queue ? drv::polygon_mode::LINE : drv::polygon_mode::FILL;
		for (const recorded_draw& d : pass.draws) {
			BOOST_TEST_CONTEXT("pass " << pass.name) {
				BOOST_TEST((d.pipeline.polygon == expected));
			}
		}
	}
}

BOOST_AUTO_TEST_CASE(NoDebugGeometry_RunsNoDebugPass)
{
	pipeline_call_fixture fx;
	auto& world = fx.add_world("no_debug");
	fx.add_camera(world, 0, k_vp);
	populate_full_scene(fx, world, k_no_debug_lines);

	const recorded_frame frame = fx.capture_frame();
	check_golden(frame, "no_debug_lines");
	// With no line in any packet the debug pass begins no render pass and draws nothing.
	const std::vector<std::string> expected_names{ "prepass", "opaque_screen", "sky_screen", "transparent", "compose" };
	BOOST_TEST(pass_names(frame) == expected_names, boost::test_tools::per_element());
	BOOST_TEST(!draws_lines(frame));
}

namespace
{
	rnd::compiled_pipeline compiled_from_text(pipeline_call_fixture& fx, const res::tag& tag, std::string_view text)
	{
		auto& rs = fx.storage.require<res::resource_system>();
		BOOST_REQUIRE(rs.store(tag, test_util::to_bytes(std::string{ text })));
		const auto handle = rs.require_sync<rnd::pipeline_desc>(tag);
		BOOST_REQUIRE(handle.get_sync());
		rnd::compiled_pipeline pipeline = rnd::compile_pipeline(rs, fx.storage.require<desc::desc_system>(), handle);
		BOOST_REQUIRE(pipeline.ok());
		return pipeline;
	}
}

BOOST_AUTO_TEST_CASE(AClearPass_BeginsOneRenderPassThatClearsItsTargetAndDrawsNothing)
{
	pipeline_call_fixture fx;
	auto& world = fx.add_world("clear");
	fx.add_camera(world, 0, k_vp);
	populate_full_scene(fx, world);
	BOOST_TEST(fx.storage.require<rnd::render_system>().set_pipeline(compiled_from_text(fx,
		res::tag::make("pipelines/__clear__.pipeline.desc"),
		R"({"__type":"pipeline_desc","__version":1,"targets":{"depth":{"format":"D32","size":"view"}},
			"passes":[{"__type":"pass_desc","__version":1,"name":"wipe","primitive":"clear",
			"targets":{"depth":{"name":"depth","load":"clear"}}}]})")).empty());

	const recorded_frame frame = fx.capture_frame();
	BOOST_REQUIRE_EQUAL(frame.passes.size(), 1u);
	BOOST_TEST(frame.passes[0].draws.empty());
	BOOST_TEST(frame.passes[0].ended);
	BOOST_REQUIRE(frame.passes[0].depth.has_value());
	BOOST_TEST((frame.passes[0].depth->load == drv::load_op::clear));
}

// The override replaces the program of every object of its pass; each material keeps its defines, and the frame's vertex
// stream is left out, as the override reads the vertex of a scene mesh.
BOOST_FIXTURE_TEST_CASE(AShaderOverride_DrawsItsProgramWithTheMaterialsDefines_AndSkipsTheFrameStream, stream_fixture)
{
	add_mesh(*world, "box", k_box_geom, k_box_vertices, k_box_indices,
		make_material("box", scn::pass_queue::OPAQUE, "shaders/scene.shader.desc"), { 0.f, 0.f, -6.f });
	const auto draws_of_opaque = [](const recorded_frame& frame) {
		const auto pass = std::ranges::find(frame.passes, "opaque_screen", &recorded_pass::name);
		BOOST_REQUIRE(pass != frame.passes.end());
		return pass->draws;
	};
	const std::vector<recorded_draw> own = draws_of_opaque(capture_frame());
	BOOST_REQUIRE_EQUAL(own.size(), 2u);

	auto& rs = storage.require<res::resource_system>();
	const auto handle = rs.require_sync<rnd::pipeline_desc>(rs.engine_file("pipelines/default.pipeline.desc"));
	BOOST_REQUIRE(handle.get_sync());
	rnd::compiled_pipeline pipeline = rnd::compile_pipeline(rs, storage.require<desc::desc_system>(), handle);
	const auto opaque = std::ranges::find(pipeline.passes, "opaque_screen", &rnd::compiled_pipeline_pass::name);
	BOOST_REQUIRE(opaque != pipeline.passes.end());
	BOOST_REQUIRE(opaque->pass.shader.has_value());
	opaque->pass.shader->shader_override = res::tag::make("shaders/mix_opaque_trans_scene.shader.desc");
	BOOST_TEST(storage.require<rnd::render_system>().set_pipeline(pipeline).empty());

	const recorded_frame frame = capture_frame();
	BOOST_TEST(stream_draws(frame, "opaque_screen").empty());
	BOOST_TEST(stream_draws(frame, "prepass").size() == 1u);
	const std::vector<recorded_draw> overridden = draws_of_opaque(frame);
	BOOST_REQUIRE_EQUAL(overridden.size(), 1u);
	BOOST_TEST(overridden[0].index_count == k_box_indices);
	BOOST_TEST(overridden[0].pipeline.shader.fragment_title.starts_with("mix_opaque_trans_scene"));
	const auto mesh = std::ranges::find(own, static_cast<unsigned int>(k_box_indices), &recorded_draw::index_count);
	BOOST_REQUIRE(mesh != own.end());
	for (const std::string& define : mesh->pipeline.shader.defines) {
		BOOST_TEST(has_define(overridden[0].pipeline.shader, define), define);
	}
}

// A fullscreen pass's bind group follows its own inputs, with the params' block or without, in a repeat group too.
BOOST_AUTO_TEST_CASE(AFullscreenPassWithOneInput_DrawsUnderTheValidationDriver)
{
	pipeline_call_fixture fx;
	auto& world = fx.add_world("one_input");
	fx.add_camera(world, 0, k_vp);
	const auto screen = [](std::string_view name, std::string_view in, std::string_view out, std::string_view params) {
		return std::format(R"({{"__type":"pass_desc","__version":1,"name":"{}","primitive":"fullscreen",
			"shader":{{"vertex":"res://shaders/composition.vert","fragment":"res://shaders/composition.frag"}},
			"inputs":[{{"name":"{}"}}],"params":{},"targets":{{"color":[{{"name":"{}","load":"clear"}}]}}}})", name, in, params, out);
	};
	BOOST_TEST(fx.storage.require<rnd::render_system>().set_pipeline(compiled_from_text(fx,
		res::tag::make("pipelines/__one_input__.pipeline.desc"),
		std::format(R"({{"__type":"pipeline_desc","__version":1,
			"targets":{{"ping":{{"format":"RGBA8","size":"view"}},"pong":{{"format":"RGBA8","size":"view"}}}},
			"passes":[{{"__type":"pass_desc","__version":1,"name":"start","primitive":"clear",
			"targets":{{"color":[{{"name":"ping","load":"clear"}}]}}}},{},{},
			{{"repeat":{{"count":2,"swap":["ping","pong"]}},"passes":[{}]}}]}})",
			screen("plain", "ping", "pong", "{}"), screen("with_params", "pong", "ping", R"({"radius":2})"),
			screen("blur", "ping", "pong", R"({"radius":3})")))).empty());

	const recorded_frame frame = fx.capture_frame();	// with no validation error
	const std::vector<std::string> expected{ "plain", "with_params", "blur#0", "blur#1" };
	std::vector<std::string> drawn;
	for (const recorded_pass& pass : frame.passes) {
		if (!pass.draws.empty()) drawn.push_back(pass.name);
	}
	BOOST_TEST(drawn == expected, boost::test_tools::per_element());
}

namespace
{
	const res::tag k_hud_rt(res::tag::memory, "__overlay_hud_rt");

	// Each view wipes its picture; the overlays come after.
	constexpr std::string_view k_overlay_pipeline = R"({"__type":"pipeline_desc","__version":1,"passes":[
		{"__type":"pass_desc","__version":1,"name":"scene","primitive":"clear","targets":{"color":[{"name":"view.color","load":"clear"}]}},
		{"__type":"pass_desc","__version":1,"name":"overlays","primitive":"composite","source":"overlays",
		 "when":{"view":{"editor_camera":false,"has_overlays":true}},"targets":{"color":[{"name":"view.color"}]}}]})";

	// Stands for the extractor: puts marks and overlays on the packets after the extract stage.
	struct overlay_fixture : pipeline_call_fixture
	{
		overlay_fixture()
		{
			BOOST_TEST(storage.require<rnd::render_system>().set_pipeline(compiled_from_text(*this,
				res::tag::make("pipelines/__overlays__.pipeline.desc"), k_overlay_pipeline)).empty());
			BOOST_REQUIRE(stages().add_stage("lay_overlays", app::builtin_stage::extract, app::stage_side::after, [this](app::stage_context&) {
				for (auto& packet : storage.require<rnd::frame_context>().data.require<std::pmr::vector<rnd::render_packet_t>>()) {
					if (change) change(packet);
				}
			}));
		}
		~overlay_fixture() { stages().remove_stage("lay_overlays"); }

		app::frame_stage_registry& stages() { return storage.require<app::frame_stage_registry>(); }

		rnd::view_overlay hud(glm::ivec4 rect, std::int32_t z = 0)
		{
			rnd::view_overlay overlay;
			overlay.texture = storage.require<rnd::render_system>().get_texture_manager().reserve(k_hud_rt);
			overlay.rect_px = rect;
			overlay.z = z;
			return overlay;
		}

		void use(std::string_view name, std::string_view text)
		{
			BOOST_TEST(storage.require<rnd::render_system>().set_pipeline(compiled_from_text(*this,
				res::tag::make(std::format("pipelines/{}.pipeline.desc", name)), text)).empty());
		}

		// The passes of a frame, with "module" where the passes of a module ran.
		std::vector<std::string> names_with_a_module();

		std::function<void(rnd::render_packet_t&)> change;
	};

	// Begins a render pass of its own, so the record has its place in the frame.
	class marking_pass final : public rnd::render_pass_interface
	{
	public:
		void execute(rnd::render_context& context, drv::driver_interface& driver) override
		{
			seen.push_back(context.packets().size());
			drv::render_pass_desc pass;
			pass.debug_name = "module";
			pass.backbuffer = true;
			driver.begin_render_pass(pass);
			driver.end_render_pass();
		}
		std::vector<std::size_t> seen;
	};

	std::vector<std::string> overlay_fixture::names_with_a_module()
	{
		const auto added = std::make_shared<marking_pass>();
		auto& render = storage.require<rnd::render_system>();
		render.add_render_pass(added);
		const recorded_frame frame = capture_frame();
		render.remove_render_pass(added);
		BOOST_TEST(std::ranges::all_of(added->seen, [](std::size_t packets) { return packets == 1; }));
		return pass_names(frame);
	}
}

BOOST_AUTO_TEST_CASE(OverlaysOfEqualZ_KeepTheirOrder)
{
	std::vector<rnd::view_overlay> overlays(4);
	const int z[]{ 5, 0, 5, -1 };
	for (std::size_t i = 0; i < overlays.size(); ++i) {
		overlays[i].z = z[i];
		overlays[i].rect_px.x = static_cast<int>(i);
	}
	rnd::sort_overlays_by_z(overlays);
	std::vector<int> order;
	for (const rnd::view_overlay& overlay : overlays) order.push_back(overlay.rect_px.x);
	BOOST_TEST(order == (std::vector<int>{ 3, 1, 0, 2 }), boost::test_tools::per_element());
}

// Counted from the top left corner, y down, in a view with an offset: the quad is in the clip space of the view's rectangle.
BOOST_FIXTURE_TEST_CASE(AnOverlay_IsDrawnPremultipliedInItsRectangleOfTheView, overlay_fixture)
{
	add_camera(add_world("hud"), 5, { 0, 0, 64, 32 }, k_hud_rt);
	add_camera(add_world("room"), 0, { 8, 12, 320, 200 });
	change = [this](rnd::render_packet_t& packet) {
		if (packet.camera.render_priority != 0) return;
		packet.overlays.push_back(hud({ 80, 0, 160, 50 }));
		packet.overlays.back().uv_rect = { 0.25f, 0.f, 0.5f, 1.f };
	};

	const recorded_frame frame = capture_frame();
	BOOST_TEST(pass_names(frame) == (std::vector<std::string>{ "scene", "scene", "overlays" }), boost::test_tools::per_element());
	const recorded_pass& pass = frame.passes.back();
	BOOST_TEST(pass.backbuffer);
	BOOST_TEST(pass.bound_textures == std::vector<std::string>{ std::string{ k_hud_rt.view() } }, boost::test_tools::per_element());
	BOOST_REQUIRE_EQUAL(pass.draws.size(), 1u);
	const recorded_draw& draw = pass.draws[0];
	BOOST_TEST((draw.viewport == glm::ivec4{ 8, 12, 320, 200 }));
	BOOST_TEST(draw.index_count == 6u);
	BOOST_TEST(!draw.pipeline.depth.enabled);
	BOOST_REQUIRE_EQUAL(draw.pipeline.blend.size(), 1u);
	BOOST_TEST((draw.pipeline.blend[0].src_factor == drv::blend_state::factor::ONE));
	BOOST_TEST((draw.pipeline.blend[0].dst_factor == drv::blend_state::factor::ONE_MINUS_SRC_ALPHA));

	const std::vector<float> wanted{
		-0.5f, 0.5f, 0.25f, 0.f,
		0.5f, 0.5f, 0.75f, 0.f,
		0.5f, 1.f, 0.75f, 1.f,
		-0.5f, 1.f, 0.25f, 1.f };
	std::vector<float> corners(wanted.size());
	BOOST_REQUIRE_GE(draw.geometry.small_vertices.size(), corners.size() * sizeof(float));
	std::memcpy(corners.data(), draw.geometry.small_vertices.data(), corners.size() * sizeof(float));
	for (std::size_t i = 0; i < wanted.size(); ++i) {
		BOOST_TEST(corners[i] == wanted[i], boost::test_tools::tolerance(1e-5f));
	}
}

BOOST_FIXTURE_TEST_CASE(AnOverlayWithoutARectangleOrATexture_IsNotDrawn, overlay_fixture)
{
	add_camera(add_world("hud"), 5, { 0, 0, 64, 32 }, k_hud_rt);
	add_camera(add_world("room"), 0, k_vp);
	change = [this](rnd::render_packet_t& packet) {
		if (packet.camera.render_priority != 0) return;
		packet.overlays.push_back(hud({ 0, 0, 10, 10 }, 2));
		packet.overlays.push_back(hud({ 0, 0, 0, 10 }, 1));
		packet.overlays.push_back(rnd::view_overlay{});
		packet.overlays.push_back(hud({ 0, 0, 10, 10 }, 3));
	};

	const recorded_pass pass = capture_frame().passes.back();
	BOOST_TEST(pass.name == "overlays");
	std::vector<unsigned int> quads;
	for (const recorded_draw& draw : pass.draws) quads.push_back(draw.base_vertex / 4);
	BOOST_TEST(quads == (std::vector<unsigned int>{ 2, 3 }), boost::test_tools::per_element());
}

// The conditions of the pass, not the code, keep the overlays of the game out of the Scene View.
BOOST_FIXTURE_TEST_CASE(AnEditorCamera_LeavesTheOverlaysOut, overlay_fixture)
{
	add_camera(add_world("hud"), 5, { 0, 0, 64, 32 }, k_hud_rt);
	add_camera(add_world("room"), 0, k_vp);
	change = [this](rnd::render_packet_t& packet) {
		if (packet.camera.render_priority != 0) return;
		packet.editor_camera = true;
		packet.overlays.push_back(hud({ 0, 0, 10, 10 }));
	};
	BOOST_TEST(pass_names(capture_frame()) == (std::vector<std::string>{ "scene", "scene" }), boost::test_tools::per_element());
}

BOOST_FIXTURE_TEST_CASE(APassOfAModule_RunsOncePerWindowView_UnderItsOverlays, overlay_fixture)
{
	add_camera(add_world("hud"), 5, { 0, 0, 64, 32 }, k_hud_rt);
	auto& room = add_world("room");
	add_camera(room, 0, k_vp);
	add_camera(room, 1, k_vp);
	// Drawn into a texture by the editor: the window's in the game, and the editor's own.
	add_camera(room, 2, k_vp, res::tag(res::tag::memory, "__overlay_game_rt"));
	add_camera(room, 3, k_vp, res::tag(res::tag::memory, "__overlay_scene_rt"));
	change = [this](rnd::render_packet_t& packet) {
		if (packet.camera.render_priority == 1) packet.overlays.push_back(hud({ 0, 0, 10, 10 }));
		packet.window_camera = packet.camera.render_priority == 2;
		packet.editor_camera = packet.camera.render_priority == 3;
	};
	BOOST_TEST(names_with_a_module() == (std::vector<std::string>{ "scene", "scene", "module", "scene", "module", "overlays",
		"scene", "module", "scene" }), boost::test_tools::per_element());
}

// The Game View of the editor: the window's camera draws into a texture.
BOOST_FIXTURE_TEST_CASE(AWindowViewDrawnIntoATexture_HasItsOverlaysOverThePassOfAModule, overlay_fixture)
{
	const res::tag game(res::tag::memory, "__overlay_game_rt");
	add_camera(add_world("hud"), 5, { 0, 0, 64, 32 }, k_hud_rt);
	add_camera(add_world("room"), 0, k_vp, game);
	change = [this](rnd::render_packet_t& packet) {
		if (packet.camera.render_priority != 0) return;
		packet.window_camera = true;
		packet.overlays.push_back(hud({ 0, 0, 10, 10 }));
	};
	BOOST_TEST(names_with_a_module() == (std::vector<std::string>{ "scene", "scene", "module", "overlays" }), boost::test_tools::per_element());
	const recorded_pass pass = capture_frame().passes.back();
	BOOST_TEST(!pass.backbuffer);
	BOOST_REQUIRE_EQUAL(pass.colors.size(), 1u);
	BOOST_TEST((pass.colors[0].target == game));
	BOOST_TEST(pass.draws.size() == 1u);

	// The view's own picture cannot be laid over it.
	change = [&](rnd::render_packet_t& packet) {
		if (packet.camera.render_priority != 0) return;
		packet.window_camera = true;
		packet.overlays.push_back(hud({ 0, 0, 10, 10 }));
		packet.overlays.back().texture = storage.require<rnd::render_system>().get_texture_manager().id_of(game);
	};
	const recorded_frame own = capture_frame();
	const auto laid = std::ranges::find(own.passes, "overlays", &recorded_pass::name);
	BOOST_REQUIRE(laid != own.passes.end());
	BOOST_TEST(laid->draws.empty());
}

// A composite pass that has nothing to draw is no place for the passes of a module: what follows it would cover them.
BOOST_FIXTURE_TEST_CASE(APassOfAModule_ComesAfterThePipeline_WhereNoOverlayIsDrawn, overlay_fixture)
{
	use("__unconditional__", R"({"__type":"pipeline_desc","__version":1,"passes":[
		{"__type":"pass_desc","__version":1,"name":"overlays","primitive":"composite","source":"overlays","targets":{"color":[{"name":"view.color"}]}},
		{"__type":"pass_desc","__version":1,"name":"scene","primitive":"clear","targets":{"color":[{"name":"view.color","load":"clear"}]}}]})");
	add_camera(add_world("hud"), 5, { 0, 0, 64, 32 }, k_hud_rt);
	add_camera(add_world("room"), 0, k_vp);
	BOOST_TEST(names_with_a_module() == (std::vector<std::string>{ "scene", "module", "scene" }), boost::test_tools::per_element());

	change = [this](rnd::render_packet_t& packet) {
		if (packet.camera.render_priority == 0) packet.overlays.push_back(hud({ 0, 0, 0, 10 }));
	};
	BOOST_TEST(names_with_a_module() == (std::vector<std::string>{ "scene", "overlays", "scene", "module" }), boost::test_tools::per_element());

	change = [this](rnd::render_packet_t& packet) {
		if (packet.camera.render_priority == 0) packet.overlays.push_back(hud({ 0, 0, 10, 10 }));
	};
	BOOST_TEST(names_with_a_module() == (std::vector<std::string>{ "scene", "module", "overlays", "scene" }), boost::test_tools::per_element());
}

// Whether or not the view's pipeline had anything to draw into.
BOOST_FIXTURE_TEST_CASE(APassOfAModule_RunsOnceInAWindowViewThatIsNotDrawn, overlay_fixture)
{
	add_camera(add_world("room"), 0, k_vp);
	change = [](rnd::render_packet_t& packet) { packet.camera.viewport.z = 0; };
	BOOST_TEST(names_with_a_module() == std::vector<std::string>{ "module" }, boost::test_tools::per_element());

	change = [](rnd::render_packet_t& packet) {
		packet.window_camera = true;
		packet.camera.color_targets.clear();
		packet.camera.color_targets.push_back(res::tag::make("targets/__not_there__.desc"));
	};
	BOOST_TEST(names_with_a_module() == std::vector<std::string>{ "module" }, boost::test_tools::per_element());

	// The editor's own camera is no view of the window, even in the backbuffer.
	change = [](rnd::render_packet_t& packet) { packet.editor_camera = true; };
	BOOST_TEST(names_with_a_module() == std::vector<std::string>{ "scene" }, boost::test_tools::per_element());
}

BOOST_FIXTURE_TEST_CASE(APassOfTheMainView_RunsThereOnly, overlay_fixture)
{
	use("__main__", R"({"__type":"pipeline_desc","__version":1,"passes":[
		{"__type":"pass_desc","__version":1,"name":"main","primitive":"clear","when":{"view":{"main_view":true}},
		 "targets":{"color":[{"name":"view.color","load":"clear"}]}},
		{"__type":"pass_desc","__version":1,"name":"other","primitive":"clear","when":{"view":{"main_view":false}},
		 "targets":{"color":[{"name":"view.color","load":"clear"}]}}]})");
	auto& room = add_world("room");
	for (const int layer : { 0, 1, 2 }) add_camera(room, layer, k_vp);
	change = [](rnd::render_packet_t& packet) {
		packet.main_view = packet.camera.render_priority != 1;
		// The mark of an editor's camera wins.
		packet.editor_camera = packet.camera.render_priority == 2;
	};
	BOOST_TEST(pass_names(capture_frame()) == (std::vector<std::string>{ "main", "other", "other" }), boost::test_tools::per_element());
}

// #566: both kinds of lines in one pass, over the transparent draws too.
BOOST_AUTO_TEST_CASE(DebugLinesWithAndWithoutTheDepthTest_AreTwoDrawsOfTheLastPass)
{
	pipeline_call_fixture fx;
	auto& world = fx.add_world("debug_draw");
	fx.add_camera(world, 0, k_vp);
	populate_full_scene(fx, world, k_no_debug_lines);
	const glm::vec3 from{ 0.f, 0.f, -5.f };
	scn::debug_draw::line(world.state(), from, glm::vec3{ 1.f }, { .seconds = 1e6f });
	scn::debug_draw::shape(world.state(), scn::shape::make_box(from, glm::vec3{ 1.f }), { .seconds = 1e6f, .depth_test = true });

	const recorded_frame frame = fx.capture_frame();
	BOOST_REQUIRE(!frame.passes.empty());
	const recorded_pass& pass = frame.passes.back();
	BOOST_TEST(pass.name == "debug_screen");
	BOOST_REQUIRE_EQUAL(pass.draws.size(), 2u);
	BOOST_TEST((pass.draws[0].pipeline.depth == drv::depth_state{ true, false, drv::depth_state::func::LEQUAL }));
	BOOST_TEST(pass.draws[0].index_count == 24u);
	BOOST_TEST(pass.draws[0].base_index == 0u);
	BOOST_TEST(!pass.draws[1].pipeline.depth.enabled);
	BOOST_TEST(pass.draws[1].index_count == 2u);
	BOOST_TEST(pass.draws[1].base_index == 24u);
}

BOOST_AUTO_TEST_CASE(TheUiPipeline_DrawsDebugLinesWithoutADepth)
{
	pipeline_call_fixture fx;
	auto& world = fx.add_world("ui_debug");
	fx.add_camera(world, 0, k_vp);
	auto& reg = world.state();
	reg.emplace<scn::camera_pipeline>(reg.view<scn::camera_component>().front()).pipeline = res::tag::make("pipelines/ui.pipeline.desc");
	BOOST_TEST(pass_names(fx.capture_frame()) == std::vector<std::string>{ "ui" }, boost::test_tools::per_element());

	scn::debug_draw::line(reg, glm::vec3{ 0.f }, glm::vec3{ 1.f }, { .seconds = 1e6f });
	// To a texture, where the pass would have a depth attached if its targets named one.
	reg.view<scn::camera_component>().each([](scn::camera_component& camera) {
		camera.color_targets.push_back(res::tag(res::tag::memory, "__ui_debug_rt"));
	});
	const recorded_frame frame = fx.capture_frame();
	const std::vector<std::string> expected_names{ "ui", "debug" };
	BOOST_TEST(pass_names(frame) == expected_names, boost::test_tools::per_element());
	BOOST_TEST(!pass_named(frame, "debug").depth.has_value());
}

BOOST_AUTO_TEST_CASE(APipelineWithoutTheDebugPass_SaysOnceThatItsLinesAreNotDrawn)
{
	std::atomic<int> warnings = 0;
	const engine::log_sink_handle sink = engine::add_log_sink([&](std::string_view, engine::log_level level, std::string_view message) {
		if (level == engine::log_level::warn && message.find("has no debug_lines pass") != std::string_view::npos) ++warnings;
	});
	pipeline_call_fixture fx;
	auto& world = fx.add_world("no_debug_pass");
	fx.add_camera(world, 0, k_vp);
	const res::tag plain{ res::tag::memory, "plain.pipeline.desc" };
	BOOST_REQUIRE(fx.memory_files->store(plain, test_util::to_bytes(std::string{ R"({"__type":"pipeline_desc","__version":1,"passes":[
		{"__type":"pass_desc","__version":1,"name":"wipe","primitive":"clear","targets":{"color":[{"name":"view.color","load":"clear"}]}}]})" })));
	auto& reg = world.state();
	reg.emplace<scn::camera_pipeline>(reg.view<scn::camera_component>().front()).pipeline = plain;
	fx.capture_frame();
	BOOST_TEST(warnings == 0);

	scn::debug_draw::line(reg, glm::vec3{ 0.f }, glm::vec3{ 1.f }, { .seconds = 1e6f });
	fx.capture_frame();
	BOOST_TEST(warnings == 1);
}

// #566: a draw for each page of the atlas and each kind of depth, blended over the picture.
BOOST_AUTO_TEST_CASE(DebugLabels_AreDrawnByPage_TheTestedOnesFirst)
{
	pipeline_call_fixture fx;
	auto& world = fx.add_world("debug_text");
	fx.add_camera(world, 0, k_vp);
	const auto editor = std::make_shared<packet_editor>();
	editor->edit = [](rnd::frame_context& context, rnd::render_packet_t& packet) {
		const auto page = [&](const char* name) {
			const res::tag tag{ res::tag::memory, name };
			if (!context.textures->is_ready(context.textures->id_of(tag))) {
				context.textures->generate(tag, { 2, 2 }, drv::texture_header::TYPE::RGBA8, std::vector<unsigned char>(16, 255));
			}
			return context.textures->id_of(tag);
		};
		const auto add = [&](const glm::vec3& at, rnd::texture_id on, bool depth_test) {
			rnd::debug_glyph_t glyph;
			glyph.at = at;
			glyph.rect_px = { 0.f, -8.f, 8.f, 8.f };
			glyph.uv_rect = { 0.f, 0.f, 1.f, 1.f };
			glyph.page = on;
			glyph.depth_test = depth_test;
			packet.debug_draws.glyphs.push_back(glyph);
		};
		const glm::vec3 seen{ 0.f, 0.f, -5.f };
		const glm::vec3 behind{ 0.f, 0.f, 5.f };
		const rnd::texture_id first = page("debug_text/first");
		add(seen, first, false);
		add(seen, first, false);
		add(seen, page("debug_text/second"), false);
		add(behind, first, false);
		add(seen, first, true);
	};
	fx.storage.require<rnd::frame_assembler>().add_extractor(editor);

	const recorded_frame frame = fx.capture_frame();
	const recorded_pass& pass = pass_named(frame, "debug_screen");
	BOOST_REQUIRE_EQUAL(pass.draws.size(), 3u);
	BOOST_TEST(pass.draws[0].pipeline.depth.enabled);
	BOOST_TEST(pass.draws[0].index_count == 6u);
	BOOST_TEST(!pass.draws[1].pipeline.depth.enabled);
	BOOST_TEST(pass.draws[1].index_count == 12u);
	BOOST_TEST(pass.draws[1].base_index == 6u);
	BOOST_TEST(pass.draws[2].index_count == 6u);
	BOOST_TEST(pass.draws[2].base_index == 18u);
	for (const recorded_draw& draw : pass.draws) {
		BOOST_TEST(draw.pipeline.shader.vertex_title == "debug_text.vert");
		BOOST_TEST(!draw.pipeline.depth.write_mask);
		BOOST_REQUIRE_EQUAL(draw.pipeline.blend.size(), 1u);
		BOOST_TEST(draw.pipeline.blend[0].enabled);
	}
}

BOOST_AUTO_TEST_SUITE_END()
