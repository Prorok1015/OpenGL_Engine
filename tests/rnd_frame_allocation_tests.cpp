#include <boost/test/unit_test.hpp>
#include "heap_allocation_counter.hpp"

#if SNK_TEST_COUNTS_HEAP

#include "module_pass_type.hpp"
#include "rnd_pipeline_call_fixture.hpp"
#include "rnd_test_fonts.hpp"
#include <snk/render/text/rnd_glyph_atlas_feeder.h>
#include <snk/render/text/rnd_glyph_rasterizer.h>
#include <snk/render/text/rnd_text_services.h>
#include <snk/scene/scn_text.h>
#include <snk/scene/scn_text_effects.h>
#include <snk/render/rnd_extractor_interface.h>
#include <snk/render/rnd_frame_assembler.h>
#include <snk/render/rnd_frame_stream.h>
#include <snk/render/rnd_material_instance_cache.h>
#include <snk/render/skinning/rnd_skinning_manager.h>
#include <snk/scene/level/scn_world_display.h>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/scn_debug_draw.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/scene/ui/scn_ui_line.h>
#include <snk/scene/ui/scn_ui_style.h>
#include <snk/render/rnd_compiled_pipeline.h>
#include <snk/render/rnd_pipeline_pass_registry.h>
#include "pipeline/rnd_pipeline_library.h"
#include "rnd_frame_stream_buffer.h"
#include <snk/common/eng_frame_metrics.h>
#include <snk/config/cfg_variables.h>
#include <snk/desc/desc_system.h>
#include <boost/json.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <string_view>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <memory>
#include <memory_resource>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

// A warmed-up frame takes nothing from the heap in its render stage (EPIC-85 section 6, #1629).

namespace
{
	constexpr glm::ivec4 k_viewport{ 0, 0, 320, 200 };
	constexpr int k_warm_up_frames = 16;
	constexpr int k_counted_frames = 6;

	struct counted_frame
	{
		std::size_t allocations = 0;
		std::size_t bytes = 0;
		std::size_t passes = 0;
		std::size_t draws = 0;
		std::size_t lines = 0;
		std::string report;
	};

	// Without the validation decorator: its messages and records are not the frame's.
	struct frame_allocation_fixture : test_util::render_scene_fixture
	{
		frame_allocation_fixture() : render_scene_fixture(false)
		{
			auto* driver = dynamic_cast<rnd::driver::null::driver*>(storage.require<rnd::render_system>().get_driver());
			BOOST_REQUIRE(driver);
			// The engine's own render body runs between the two.
			auto& stages = storage.require<app::frame_stage_registry>();
			BOOST_REQUIRE(stages.add_stage("test_count_begin", app::builtin_stage::render, app::stage_side::before,
				[this, driver](app::stage_context&) {
					calls_before = driver->calls();
					lines_before = driver->draws_with(rnd::driver::RENDER_MODE::LINE);
					heap.emplace();
				}));
			BOOST_REQUIRE(stages.add_stage("test_count_end", app::builtin_stage::render, app::stage_side::after,
				[this, driver](app::stage_context&) {
					heap->stop();
					counted.push_back({ heap->count(), heap->bytes(), driver->calls().render_pass_begins - calls_before.render_pass_begins,
						driver->calls().draws - calls_before.draws, driver->draws_with(rnd::driver::RENDER_MODE::LINE) - lines_before,
						test_util::heap_allocation_report() });
					heap.reset();
				}));
		}

		// Each frame of `count` as the counter saw its render stage.
		std::vector<counted_frame> frames(int count)
		{
			counted.clear();
			BOOST_REQUIRE_EQUAL(run_frames(count), count);
			return counted;
		}

	private:
		std::vector<counted_frame> counted;
		std::optional<test_util::heap_allocation_counter> heap;
		rnd::driver::null::driver::call_counts calls_before;
		std::size_t lines_before = 0;
	};

	// One more line of every shown skeleton: it joins the bone to its parent.
	void add_bone(scn::world_context& world)
	{
		auto& reg = world.state();
		const entt::entity parent = reg.create();
		reg.emplace<scn::local_transform>(parent);
		reg.emplace<scn::world_transform>(parent);
		const entt::entity bone = reg.create();
		reg.emplace<scn::local_transform>(bone);
		reg.emplace<scn::world_transform>(bone);
		reg.emplace<scn::parent_component>(bone, scn::parent_component{ parent });
		reg.emplace<scn::bone_component>(bone, scn::bone_component{ glm::mat4{ 1.0f }, 0 });
	}

	// What UI and text add to a packet (#1623): a quad of the frame's vertex stream and a draw with a texture, a region and a
	// clip rect of its own.
	struct per_draw_extractor final : rnd::extractor_interface
	{
		res::res_handle<scn::material_desc> material;

		void extract(rnd::frame_context& context) override
		{
			const res::tag card{ res::tag::memory, "frame_allocation/card" };
			if (!context.textures->is_ready(context.textures->id_of(card))) {
				context.textures->generate(card, { 2, 2 }, rnd::driver::texture_header::TYPE::RGBA8, std::vector<unsigned char>(16, 255));
			}
			const rnd::stream_quad quad{};
			for (rnd::render_packet_t& packet : context.data.require<std::pmr::vector<rnd::render_packet_t>>()) {
				const rnd::stream_range range = context.data.require<rnd::frame_stream>().append_quads({ &quad, 1 });
				rnd::per_draw_params own;
				own.texture = context.textures->id_of(card);
				own.uv_rect = { 0.5f, 0.f, 0.5f, 1.f };
				own.clipped = 1;
				own.clip_rect = { 10, 10, 50, 50 };
				const auto place = static_cast<std::uint32_t>(packet.per_draw.size());
				packet.per_draw.push_back(own);

				rnd::draw_call_t draw;
				draw.geometry = rnd::frame_stream_geometry;
				draw.material = context.materials->acquire(material.get_sync(), false, false);
				draw.ind_begin = range.ind_begin;
				draw.indices_count = range.indices_count;
				draw.per_draw.index = place;
				packet.transparent_draws.push_back(draw);
				// Not the monitor nor a text: their draws have their own.
				const auto mesh = std::ranges::find_if(packet.opaque_draws, [&](const rnd::draw_call_t& dc) { return !packet.per_draw_of(dc); });
				BOOST_REQUIRE(mesh != packet.opaque_draws.end());
				mesh->per_draw.index = place;
			}
		}
	};

	// Opaque, transparent and MIX meshes, a sky and a skeleton line, seen by two cameras of the window and one of a texture.
	// The layers are out of order whichever way the cameras are walked, so the packets are sorted every frame.
	scn::world_context& populate(frame_allocation_fixture& fx)
	{
		auto& world = fx.add_world("main");
		fx.add_camera(world, 1, k_viewport, {}, scn::camera_clear::depth);
		fx.add_camera(world, 0, k_viewport);
		fx.add_camera(world, 2, k_viewport, res::tag(res::tag::memory, "__frame_allocation_color_rt"));

		const res::tag box = res::tag::make("shapes/box.geom.desc");
		const auto opaque = fx.make_material("opaque", scn::pass_queue::OPAQUE, "shaders/scene.shader.desc");
		const auto transparent = fx.make_material("transparent", scn::pass_queue::TRANSPARENT, "shaders/mix_opaque_trans_scene.shader.desc");
		const auto mix = fx.make_material("mix", scn::pass_queue::MIX, "shaders/mix_opaque_trans_scene.shader.desc");
		const entt::entity monitor = fx.add_mesh(world, "opaque_box", box, 24, 36, opaque, { 0.f, 0.f, -6.f });
		// Shows the texture camera of its own world: the views are drawn out of the order of their layers.
		scn::world_display display;
		display.world = "main";
		world.state().emplace<scn::world_display>(monitor, std::move(display));
		fx.add_mesh(world, "transparent_box", box, 24, 36, transparent, { 1.f, 0.f, -8.f });
		fx.add_mesh(world, "mix_box", box, 24, 36, mix, { -1.f, 0.f, -4.f });
		const auto per_draw = std::make_shared<per_draw_extractor>();
		per_draw->material = transparent;
		fx.storage.require<rnd::frame_assembler>().add_extractor(per_draw);
		// Panels of both materials, one with a texture and a clip rect (#1636).
		for (const bool premultiplied : { false, true }) {
			auto& reg = world.state();
			const entt::entity panel = reg.create();
			reg.emplace<scn::world_transform>(panel, scn::world_transform{ glm::translate(glm::mat4{ 1.f }, glm::vec3{ 0.f, 0.f, -5.f }) });
			reg.emplace<scn::ui_image>(panel, scn::ui_image{ .texture = premultiplied ? res::tag{ res::tag::memory, "frame_allocation/card" } : res::tag{},
				.border = glm::vec4{ 0.1f }, .uv_border = glm::vec4{ 0.25f }, .premultiplied = premultiplied });
			// And a look of its state (#1786).
			reg.emplace<scn::ui_capture>(panel).disabled = true;
			reg.emplace<scn::ui_style>(panel).disabled = scn::ui_state_look{ .color = glm::vec4{ 0.5f },
				.texture = res::tag{ res::tag::memory, "frame_allocation/card" }, .uv_rect = {} };
			if (premultiplied) reg.emplace<scn::ui_clip_rect>(panel, scn::ui_clip_rect{ { -1.f, -1.f }, { 1.f, 0.5f } });
		}
		fx.add_skybox(world);
		fx.add_skeleton_debug_line(world, { 0.f, 0.f, -5.f }, { 0.f, 2.f, -5.f });
		return world;
	}

	struct square_rasterizer : rnd::glyph_rasterizer_interface
	{
		batch_result rasterize(std::span<const std::byte>, std::uint32_t, std::span<const rnd::glyph_request> requests,
			std::stop_token) const override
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

	// The stream draws whose texture of their own is an atlas page.
	struct text_draw_counter final : rnd::extractor_interface
	{
		rnd::text_services* services = nullptr;
		std::size_t draws = 0;

		void extract(rnd::frame_context& context) override
		{
			draws = 0;
			for (const rnd::render_packet_t& packet : context.data.require<std::pmr::vector<rnd::render_packet_t>>()) {
				for (const auto* list : { &packet.opaque_draws, &packet.transparent_draws }) {
					for (const rnd::draw_call_t& draw : *list) {
						const rnd::per_draw_params* own = packet.per_draw_of(draw);
						draws += own && own->texture == services->page_texture(0) ? 1 : 0;
					}
				}
			}
		}
	};

	// A blend and a cutout text, both with an outline and a shadow; the camera of layer 0 is orthographic, so its texts are snapped to its pixels.
	std::shared_ptr<text_draw_counter> add_texts(frame_allocation_fixture& fx, scn::world_context& world)
	{
		auto& resources = fx.storage.require<res::resource_system>();
		resources.registrate_adapter<test_fonts::tfont_adapter>(test_fonts::tfont_adapter::INFO);
		auto& services = fx.storage.require<rnd::text_services>();
		services.set_glyph_rasterizer(std::make_shared<square_rasterizer>(),
			[](rnd::glyph_atlas_feeder::batch_work work, rnd::glyph_atlas_feeder::batch_done done) {
				done(work(std::stop_token{}));
			});
		const res::tag font{ "memory://t/a.tfont" };
		fx.memory_files->files[font] = test_util::to_bytes("glyph 65 600\nglyph 66 700\n");
		auto& reg = world.state();
		for (const auto [camera, component] : reg.view<scn::camera_component>().each()) {
			if (component.layer != 0) continue;
			component.projection = scn::camera_projection::ortho;
			component.ortho_size = 10.f;
		}
		for (const scn::text_render_mode mode : { scn::text_render_mode::blend, scn::text_render_mode::cutout }) {
			const entt::entity e = reg.create();
			scn::text_component text;
			text.text = "AB";
			text.font = font;
			text.size = 2.f;
			text.render_mode = mode;
			// One of them in a container (#1636), which cuts it in every view.
			if (mode == scn::text_render_mode::cutout) reg.emplace<scn::ui_clip_rect>(e, scn::ui_clip_rect{ { -1.f, -1.f }, { 1.f, 1.f } });
			reg.emplace<scn::text_component>(e, std::move(text));
			reg.emplace<scn::text_effects>(e, scn::text_effects{ .outline_width = 0.05f, .shadow_offset = { 0.05f, 0.05f } });
			glm::mat4 at{ 1.f };
			at[3] = { -1.f, 1.f, -5.f, 1.f };
			reg.emplace<scn::world_transform>(e, scn::world_transform{ at });
		}
		auto counter = std::make_shared<text_draw_counter>();
		counter->services = &services;
		fx.storage.require<rnd::frame_assembler>().add_extractor(counter);
		return counter;
	}

	std::string engine_pipeline_text()
	{
		std::ifstream in(std::string(SNK_CORE_RES_DIR) + "/pipelines/default.pipeline.desc", std::ios::binary);
		return std::string{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
	}

	// The camera of the texture draws with a pipeline of its own.
	void name_own_pipeline(frame_allocation_fixture& fx, scn::world_context& world, const std::string& text = engine_pipeline_text())
	{
		const res::tag own{ res::tag::memory, "__frame_allocation.pipeline.desc" };
		const std::byte* data = reinterpret_cast<const std::byte*>(text.data());
		BOOST_REQUIRE(fx.memory_files->store(own, std::vector<std::byte>(data, data + text.size())));
		auto& reg = world.state();
		for (const auto [camera, component] : reg.view<scn::camera_component>().each()) {
			if (component.layer != 2) continue;
			scn::camera_pipeline view;
			view.pipeline = own;
			reg.emplace<scn::camera_pipeline>(camera, view);
		}
	}

	// `passes`: prepass, opaque, sky, transparent, debug lines and composition of each of the three cameras.
	void check_no_allocations(const std::vector<counted_frame>& frames, std::size_t passes = 18u)
	{
		for (std::size_t i = 0; i < frames.size(); ++i) {
			const counted_frame& frame = frames[i];
			BOOST_TEST(frame.passes == passes, "frame " << i << " began " << frame.passes << " passes");
			BOOST_TEST(frame.lines == 3u, "frame " << i << " drew the lines of " << frame.lines << " cameras");
			BOOST_TEST(frame.draws > frame.lines);
			BOOST_TEST(frame.allocations == 0u, "frame " << i << " made " << frame.allocations << " heap allocations ("
				<< frame.bytes << " bytes) in render:\n" << frame.report);
		}
	}
}

BOOST_AUTO_TEST_SUITE(RndFrameAllocationTests)

// Else the zero below could mean a counter that sees only the test program.
BOOST_AUTO_TEST_CASE(TheCounterSeesAnAllocationOfTheEngine)
{
	const res::tag skin = res::tag::make("a_skin_whose_indices_the_engine_builds.desc");
	rnd::skinning_manager skins;
	skins.register_weights(skin, { { 1u, 2u }, { 3u } });

	test_util::heap_allocation_counter heap;
	const std::vector<std::uint32_t> indices = skins.build_indices(skin);
	heap.stop();

	BOOST_TEST(!indices.empty());
	BOOST_TEST(heap.count() >= 2u);
	BOOST_TEST(heap.bytes() >= indices.size() * sizeof(std::uint32_t));
}

BOOST_AUTO_TEST_CASE(AWarmFrame_TakesNothingFromTheHeapInRender)
{
	frame_allocation_fixture fx;
	auto& world = populate(fx);
	name_own_pipeline(fx, world);
	test_util::pump(fx.tasks);
	fx.frames(k_warm_up_frames);

	check_no_allocations(fx.frames(k_counted_frames));
}

// #1815: the metrics cost nothing while nobody looks at them.
BOOST_AUTO_TEST_CASE(AWarmFrameWithMetricsNobodyWatches_TakesNothingFromTheHeapInRender)
{
	ds::frame_metrics metrics;
	frame_allocation_fixture fx;
	fx.storage.require<rnd::render_system>().set_metrics(&metrics);
	populate(fx);
	test_util::pump(fx.tasks);
	fx.frames(k_warm_up_frames);

	check_no_allocations(fx.frames(k_counted_frames));
}

BOOST_AUTO_TEST_CASE(AWarmFrameWithAScreenDisplay_TakesNothingFromTheHeapInRender)
{
	frame_allocation_fixture fx;
	auto& world = populate(fx);
	auto& reg = world.state();
	for (const int z : { 1, 0 }) {
		scn::world_display display;
		display.world = "main";
		display.output = scn::display_output::screen;
		display.z = z;
		reg.emplace<scn::world_display>(reg.create(), std::move(display));
	}
	test_util::pump(fx.tasks);
	fx.frames(k_warm_up_frames);

	// The overlays over the upper camera of the window.
	check_no_allocations(fx.frames(k_counted_frames), 19u);
}

BOOST_AUTO_TEST_CASE(AWarmFrameWithTexts_TakesNothingFromTheHeapInRender)
{
	frame_allocation_fixture fx;
	auto& world = populate(fx);
	const auto texts = add_texts(fx, world);
	test_util::pump(fx.tasks);
	fx.frames(k_warm_up_frames);

	check_no_allocations(fx.frames(k_counted_frames));
	// Two texts, three cameras.
	// In each of the three views one of the blend text and a draw a layer of the cutout one.
	BOOST_TEST(texts->draws == 12u);
	fx.storage.require<res::resource_system>().unregistrate_adapter(test_fonts::tfont_adapter::INFO);
}

// The first frame with more lines than any before it, as long as the vertex buffer has room for them.
BOOST_AUTO_TEST_CASE(AWarmFrameWithMoreDebugLines_TakesNothingFromTheHeapInRender)
{
	frame_allocation_fixture fx;
	auto& world = populate(fx);
	test_util::pump(fx.tasks);
	fx.frames(k_warm_up_frames);

	add_bone(world);
	check_no_allocations(fx.frames(1));
}

// #2261: the links of a graph of 600 nodes.
BOOST_AUTO_TEST_CASE(AWarmFrameWithSixHundredUiLines_TakesNothingFromTheHeapInRender)
{
	frame_allocation_fixture fx;
	auto& world = populate(fx);
	auto& reg = world.state();
	for (int i = 0; i < 600; ++i) {
		const entt::entity link = reg.create();
		const glm::vec2 from{ static_cast<float>(i % 30), static_cast<float>(i / 30) };
		reg.emplace<scn::ui_rect>(link, scn::ui_rect{ from, from });
		reg.emplace<scn::ui_line>(link, scn::ui_line{ { { 0.f, 0.f }, { 8.f, 8.f } } });
	}
	test_util::pump(fx.tasks);
	fx.frames(k_warm_up_frames);

	const auto frames = fx.frames(k_counted_frames);
	check_no_allocations(frames);
	BOOST_TEST(frames.front().draws >= 600u);
}

// #566: the lines of the game's code beside those of the skeleton, in the same draws.
BOOST_AUTO_TEST_CASE(AWarmFrameWithDebugDraw_TakesNothingFromTheHeapInRender)
{
	frame_allocation_fixture fx;
	auto& world = populate(fx);
	scn::debug_draw::shape(world.state(), scn::shape::make_sphere({ 0.f, 0.f, -5.f }, 1.f), { .seconds = 1e6f });
	test_util::pump(fx.tasks);
	fx.frames(k_warm_up_frames);

	check_no_allocations(fx.frames(k_counted_frames));
}

BOOST_AUTO_TEST_CASE(AWarmFrameWithAPassOfAModule_TakesNothingFromTheHeapInRender)
{
	frame_allocation_fixture fx;
	const rnd::pass_type_registration registration = fx.storage.require<rnd::render_system>().pass_registry().add(std::make_shared<test_util::fill_pass_type>());
	scn::world_context& world = populate(fx);
	boost::json::object pipeline = boost::json::parse(engine_pipeline_text()).as_object();
	pipeline.at("passes").as_array().push_back(boost::json::parse(R"({"__type":"pass_desc","__version":1,"name":"outline",
		"primitive":"game.fill","targets":{"color":[{"name":"view.color","load":"load"}]}})"));
	name_own_pipeline(fx, world, boost::json::serialize(pipeline));
	fx.frames(k_warm_up_frames);
	BOOST_TEST(fx.storage.require<rnd::render_system>().pipeline_problems().empty());
	check_no_allocations(fx.frames(k_counted_frames), 19);
}

// The library checks the settings its pipelines were built by at every frame.
BOOST_AUTO_TEST_CASE(AWarmUpdateOfAPipelineWithASettingsCondition_TakesNothingFromTheHeap)
{
	CFG_VAR_DEF_BOOL(cfg_flag, "test/allocation_pipeline_flag", true);
	frame_allocation_fixture fx;
	const res::tag tag{ res::tag::memory, "__gated.pipeline.desc" };
	const std::string_view text = R"({"__type":"pipeline_desc","__version":1,"targets":{"depth":{"format":"D32","size":"view"}},
		"passes":[{"__type":"pass_desc","__version":1,"name":"wipe","primitive":"clear",
		"targets":{"depth":{"name":"depth","load":"clear"}},
		"when":{"settings":[{"key":"test/allocation_pipeline_flag","equals":true}]}}]})";
	const std::byte* data = reinterpret_cast<const std::byte*>(text.data());
	BOOST_REQUIRE(fx.memory_files->store(tag, std::vector<std::byte>(data, data + text.size())));
	rnd::frame_stream_buffer stream;
	rnd::pipeline_library library(fx.storage.require<res::resource_system>(), fx.storage.require<desc::desc_system>(),
		fx.storage.require<rnd::render_system>().pass_registry(), stream);
	(void)library.find(tag);
	test_util::pump(fx.tasks);
	library.update();
	BOOST_REQUIRE(library.find(tag));

	test_util::heap_allocation_counter heap;
	library.update();
	heap.stop();
	BOOST_TEST(heap.count() == 0u, test_util::heap_allocation_report());
}

BOOST_AUTO_TEST_SUITE_END()

#endif
