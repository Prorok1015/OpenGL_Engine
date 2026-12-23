#include <boost/test/unit_test.hpp>
#include "heap_allocation_counter.hpp"

#if SNK_TEST_COUNTS_HEAP

#include "rnd_pipeline_call_fixture.hpp"
#include <snk/render/rnd_extractor_interface.h>
#include <snk/render/rnd_frame_assembler.h>
#include <snk/render/rnd_frame_stream.h>
#include <snk/render/rnd_material_instance_cache.h>
#include <snk/render/skinning/rnd_skinning_manager.h>
#include <snk/scene/level/scn_world_display.h>
#include <snk/scene/scn_camera_pipeline.h>
#include "pipeline/rnd_pipeline_library.h"
#include "rnd_frame_stream_buffer.h"
#include <snk/config/cfg_variables.h>
#include <snk/desc/desc_system.h>
#include <string_view>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <memory>
#include <memory_resource>
#include <optional>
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
				// Not the monitor, which has the texture of its display.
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
		fx.add_skybox(world);
		fx.add_skeleton_debug_line(world, { 0.f, 0.f, -5.f }, { 0.f, 2.f, -5.f });
		return world;
	}

	// The camera of the texture draws with a pipeline of its own, a copy of the engine's.
	void name_own_pipeline(frame_allocation_fixture& fx, scn::world_context& world)
	{
		std::ifstream in(std::string(SNK_CORE_RES_DIR) + "/pipelines/default.pipeline.desc", std::ios::binary);
		const std::string text{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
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

	void check_no_allocations(const std::vector<counted_frame>& frames)
	{
		for (std::size_t i = 0; i < frames.size(); ++i) {
			const counted_frame& frame = frames[i];
			// Prepass, opaque, sky, transparent, debug lines and composition of each of the three cameras.
			BOOST_TEST(frame.passes == 18u, "frame " << i << " began " << frame.passes << " passes");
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
