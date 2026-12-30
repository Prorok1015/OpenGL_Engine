#include <boost/test/unit_test.hpp>
#include "rnd_pipeline_call_fixture.hpp"
#include "sky_scene.hpp"
#include <snk/game/gs_first_picture.h>
#include <snk/render/rnd_extractor_interface.h>
#include <snk/render/rnd_frame_assembler.h>
#include <snk/render/rnd_frame_context.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/window/wnd_null_window_system.h>
#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// #2195: a game shows a level when its picture is whole.

namespace
{
	using namespace std::chrono_literals;
	using screen = gs::first_picture::screen;

	struct first_picture_fixture : test_util::render_scene_fixture
	{
		struct slow_view final : rnd::extractor_interface
		{
			bool waits = false;
			void extract(rnd::frame_context& context) override { context.waits = context.waits || waits; }
		};

		first_picture_fixture()
		{
			auto& world = add_world("world");
			add_camera(world, 0, { 0, 0, 64, 64 });
			add_mesh(world, "box", res::tag::make("shapes/box.geom.desc"), 24, 36,
				make_material("box", scn::pass_queue::OPAQUE, "shaders/scene.shader.desc"));
			storage.require<rnd::frame_assembler>().add_extractor(slow);
			gs::register_first_picture_stage(stages());
			picture = &storage.construct<gs::first_picture>(contexts(), storage.require<res::resource_system>(), tasks, [this] { return now; });
		}

		~first_picture_fixture()
		{
			gs::remove_first_picture_stage(stages());
			storage.destruct<gs::first_picture>();
		}

		app::frame_stage_registry& stages() { return storage.require<app::frame_stage_registry>(); }
		scn::context_manager& contexts() { return storage.require<scn::context_manager>(); }
		scn::context_set& level() { return contexts().level_set(); }
		std::uint64_t presented() { return swapchain()->frames_presented(); }

		void run(int frames)
		{
			BOOST_REQUIRE_EQUAL(run_frames(frames), frames);
			BOOST_TEST(validating_driver()->state().total() == 0u);
		}

		std::shared_ptr<slow_view> slow = std::make_shared<slow_view>();
		std::chrono::steady_clock::time_point now{};
		gs::first_picture* picture = nullptr;
	};
}

BOOST_FIXTURE_TEST_SUITE(FirstPictureTests, first_picture_fixture)

BOOST_AUTO_TEST_CASE(AGame_IsBlackUntilItsLevelIsWhole_AndTheWorldsStand)
{
	BOOST_TEST((picture->shows() == screen::black));
	slow->waits = true;
	picture->wait_for(level(), 5s);
	run(10);
	BOOST_TEST((picture->shows() == screen::black));
	BOOST_TEST((level().mode() == ecs::run_mode::pause));
	BOOST_TEST(level().frames_run() == 1u);
	BOOST_TEST(presented() == 10u);

	slow->waits = false;
	run(10);
	BOOST_TEST((picture->shows() == screen::picture));
	BOOST_TEST((level().mode() == ecs::run_mode::play));
	BOOST_TEST(level().frames_run() > 1u);
}

BOOST_AUTO_TEST_CASE(AnotherLevel_LeavesTheLastPictureUntilItIsWhole)
{
	picture->wait_for(level(), 5s);
	run(10);
	BOOST_REQUIRE((picture->shows() == screen::picture));

	slow->waits = true;
	const std::uint64_t before = presented();
	picture->wait_for(level(), 5s);
	// The level it goes on to before it was shown.
	picture->wait_for(level(), 5s);
	run(5);
	BOOST_TEST((picture->shows() == screen::last_picture));
	BOOST_TEST(presented() == before);

	slow->waits = false;
	run(5);
	BOOST_TEST((picture->shows() == screen::picture));
	BOOST_TEST((level().mode() == ecs::run_mode::play));
	BOOST_TEST(presented() > before);
}

BOOST_AUTO_TEST_CASE(ASlowLevel_IsShownAsItIsAfterTheWait)
{
	slow->waits = true;
	picture->wait_for(level(), 5s);
	run(3);
	now += 4900ms;
	run(1);
	BOOST_TEST((picture->shows() == screen::black));
	now += 200ms;
	run(1);
	BOOST_TEST((picture->shows() == screen::picture));
	BOOST_TEST((level().mode() == ecs::run_mode::play));
}

BOOST_AUTO_TEST_CASE(AGameThatDoesNotWait_IsShownAtOnce)
{
	slow->waits = true;
	picture->wait_for(level(), 0s);
	BOOST_TEST((picture->shows() == screen::picture));
	BOOST_TEST((level().mode() == ecs::run_mode::play));
}

BOOST_AUTO_TEST_CASE(ALevelWithABrokenMaterial_IsShown)
{
	auto& resources = storage.require<res::resource_system>();
	const res::tag broken{ "memory://first_picture/broken.mat.desc" };
	BOOST_REQUIRE(test_util::store_text(resources, broken,
		R"({"__type":"material_desc","__version":3,"samplers":["memory://first_picture/none.png"],"shader":"res://shaders/none.shader.desc","queue":"opaque"})"));
	add_mesh(*contexts().find("level", "world"), "broken", res::tag::make("shapes/box.geom.desc"), 24, 36, resources.require<scn::material_desc>(broken));
	picture->wait_for(level(), 5s);
	run(15);
	BOOST_TEST((picture->shows() == screen::picture));
}

BOOST_AUTO_TEST_CASE(AWorldMadeWhileTheLevelWaits_RunsAStepToo)
{
	slow->waits = true;
	picture->wait_for(level(), 5s);
	run(3);
	BOOST_TEST(level().frames_run() == 1u);
	contexts().create_context("level", "monitor", scn::context_kind::runtime);
	run(3);
	BOOST_TEST(level().frames_run() == 2u);
	BOOST_TEST((level().mode() == ecs::run_mode::pause));

	for (int i = 0; i < 10; ++i) {
		contexts().create_context("level", "more" + std::to_string(i), scn::context_kind::runtime);
		run(2);
	}
	BOOST_TEST(level().frames_run() == 4u);
}

BOOST_AUTO_TEST_CASE(AMinimizedWindow_HasNoWholePicture)
{
	auto& window = dynamic_cast<wnd::null_window&>(*storage.require<wnd::window_system>().get_active_window());
	window.set_backbuffer_size({ 0, 0 });
	picture->wait_for(level(), 5s);
	run(15);
	BOOST_TEST((picture->shows() == screen::black));
	window.set_backbuffer_size({ 640, 480 });
	run(10);
	BOOST_TEST((picture->shows() == screen::picture));
}

BOOST_AUTO_TEST_CASE(AWindowOfAnotherSize_DoesNotKeepTheLastPicture)
{
	picture->wait_for(level(), 5s);
	run(10);
	slow->waits = true;
	picture->wait_for(level(), 5s);
	run(2);
	BOOST_TEST((picture->shows() == screen::last_picture));
	dynamic_cast<wnd::null_window&>(*storage.require<wnd::window_system>().get_active_window()).set_backbuffer_size({ 640, 480 });
	run(2);
	BOOST_TEST((picture->shows() == screen::black));
}

BOOST_AUTO_TEST_CASE(ALoadOnItsWay_KeepsThePictureBack)
{
	auto& resources = storage.require<res::resource_system>();
	const res::tag file{ "memory://first_picture/slow.desc" };
	BOOST_REQUIRE(test_util::store_text(resources, file, R"({"__type":"material_desc","__version":3})"));
	for (int i = 0; i < 20; ++i) test_util::pump(tasks);
	rnd::frame_context frame;
	frame.backbuffer_size = { 64, 64 };
	picture->wait_for(level(), 5s);
	const auto asked = resources.require<scn::material_desc>(file);
	for (int i = 0; i < 5; ++i) picture->frame_drawn(frame);
	BOOST_TEST((picture->shows() == screen::black));
	for (int i = 0; i < 20; ++i) test_util::pump(tasks);
	for (int i = 0; i < 2; ++i) picture->frame_drawn(frame);
	BOOST_TEST((picture->shows() == screen::picture));
}

BOOST_AUTO_TEST_CASE(ATextureOnItsWay_KeepsThePictureBack)
{
	auto& textures = storage.require<rnd::render_system>().get_texture_manager();
	auto& resources = storage.require<res::resource_system>();
	BOOST_REQUIRE(test_util::store_sky(resources, "late", test_util::sky_of({ 1, 2, 3 })).is_valid());
	const res::tag cubemap{ "memory://sky/late.desc" };
	const rnd::texture_id id = textures.require(cubemap);
	// Its pictures are read, but nobody has made the texture of them yet.
	for (int i = 0; i < 20; ++i) test_util::pump(tasks);
	rnd::frame_context frame;
	frame.backbuffer_size = { 64, 64 };
	frame.textures = &textures;
	picture->wait_for(level(), 5s);
	for (int i = 0; i < 5; ++i) picture->frame_drawn(frame);
	BOOST_TEST((picture->shows() == screen::black));
	for (int i = 0; i < 20 && !textures.is_ready(id); ++i) {
		textures.require(cubemap);
		test_util::pump(tasks);
	}
	BOOST_REQUIRE(textures.is_ready(id));
	for (int i = 0; i < 2; ++i) picture->frame_drawn(frame);
	BOOST_TEST((picture->shows() == screen::picture));
}

BOOST_AUTO_TEST_CASE(TheTexturesOnTheirWay_AreNeitherThoseThereNorThoseThatFailed)
{
	auto& textures = storage.require<rnd::render_system>().get_texture_manager();
	auto& resources = storage.require<res::resource_system>();
	BOOST_REQUIRE(test_util::store_sky(resources, "slow", test_util::sky_of({ 1, 2, 3 })).is_valid());
	const res::tag there{ "memory://sky/slow.desc" };
	const res::tag missing{ "memory://first_picture/missing.desc" };
	const auto ask = [&] { return std::pair{ textures.require(there), textures.require(missing) }; };
	ask();
	const std::vector<res::tag> asked = textures.loading();
	BOOST_TEST((std::ranges::find(asked, there) != asked.end()));
	auto [cubemap, none] = ask();
	for (int tries = 0; tries < 20 && !(textures.is_ready(cubemap) && textures.has_failed(none)); ++tries) {
		test_util::pump(tasks);
		ask();
	}
	BOOST_TEST(textures.is_ready(cubemap));
	BOOST_TEST(textures.has_failed(none));
	BOOST_TEST(textures.loading().empty());
}

BOOST_AUTO_TEST_SUITE_END()
