#include <boost/test/unit_test.hpp>
#include "heap_allocation_counter.hpp"

#if SNK_TEST_COUNTS_HEAP

#include "rnd_pipeline_call_fixture.hpp"
#include <snk/render/skinning/rnd_skinning_manager.h>

#include <cstddef>
#include <cstdint>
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
			auto& stages = storage.require<app::frame_stage_registry>();
			stages.clear_body(app::builtin_stage::render);
			BOOST_REQUIRE(stages.set_body(app::builtin_stage::render, [this, driver](app::stage_context& c) { count_render(c, *driver); }));
		}

		// Each frame of `count` as the counter saw its render stage.
		std::vector<counted_frame> frames(int count)
		{
			counted.clear();
			BOOST_REQUIRE_EQUAL(run_frames(count), count);
			return counted;
		}

		std::vector<counted_frame> counted;

	private:
		void count_render(app::stage_context& c, rnd::driver::null::driver& driver)
		{
			auto& render = c.storage.require<rnd::render_system>();
			auto& context = c.storage.require<rnd::frame_context>();
			const auto calls = driver.calls();
			const std::size_t lines = driver.draws_with(rnd::driver::RENDER_MODE::LINE);

			test_util::heap_allocation_counter heap;
			render.render_frame(context);
			heap.stop();

			counted.push_back({ heap.count(), heap.bytes(), driver.calls().render_pass_begins - calls.render_pass_begins,
				driver.calls().draws - calls.draws, driver.draws_with(rnd::driver::RENDER_MODE::LINE) - lines,
				test_util::heap_allocation_report() });
		}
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
		fx.add_mesh(world, "opaque_box", box, 24, 36, opaque, { 0.f, 0.f, -6.f });
		fx.add_mesh(world, "transparent_box", box, 24, 36, transparent, { 1.f, 0.f, -8.f });
		fx.add_mesh(world, "mix_box", box, 24, 36, mix, { -1.f, 0.f, -4.f });
		fx.add_skybox(world);
		fx.add_skeleton_debug_line(world, { 0.f, 0.f, -5.f }, { 0.f, 2.f, -5.f });
		return world;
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
	populate(fx);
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

BOOST_AUTO_TEST_SUITE_END()

#endif
