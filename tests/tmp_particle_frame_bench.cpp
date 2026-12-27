#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include <snk/common/logger/engine_log.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_particles.h>

#include <chrono>

// Temporary branch, never merged: a whole frame of the null backend with no emitters and with 20 000 particles (#2040).

namespace
{
	struct frame_bench_fixture : test_util::null_engine_fixture
	{
		double milliseconds_a_frame(int frames)
		{
			const auto started = std::chrono::steady_clock::now();
			BOOST_REQUIRE_EQUAL(run_frames(frames), frames);
			const std::chrono::duration<double, std::milli> took = std::chrono::steady_clock::now() - started;
			return took.count() / frames;
		}
	};
}

BOOST_FIXTURE_TEST_SUITE(TmpParticleFrameBench, frame_bench_fixture)

BOOST_AUTO_TEST_CASE(AFrameWithoutAndWithTwentyThousandParticles)
{
	auto& levels = storage.require<scn::context_manager>();
	BOOST_REQUIRE(levels.load_level(res::tag::make("levels/smoke_quads.desc")));
	test_util::pump(tasks);
	BOOST_REQUIRE_EQUAL(run_frames(10), 10);
	for (int round = 0; round < 3; ++round) egLOG_INFO("bench", "frame without emitters: {:.3f} ms", milliseconds_a_frame(600));

	entt::registry* reg = nullptr;
	levels.level_set().for_each([&](scn::world_context& world) {
		if (!reg && !world.state().view<scn::camera_component>().empty()) reg = &world.state();
	});
	BOOST_REQUIRE(reg);
	for (int i = 0; i < 20; ++i) {
		const entt::entity node = reg->create();
		reg->emplace<scn::world_transform>(node);
		auto& emitter = reg->emplace<scn::particle_emitter>(node);
		emitter.rate = 2000.f;
		emitter.max_particles = 1000;
		emitter.lifetime = { 1.f, 2.f };
		emitter.speed = { 0.1f, 0.5f };
		emitter.prewarm = 2.f;
	}
	test_util::pump(tasks);
	BOOST_REQUIRE_EQUAL(run_frames(30), 30);
	std::size_t alive = 0;
	for (const auto [e, runtime] : reg->view<scn::particle_runtime>().each()) alive += runtime.emitter.living().size();
	for (int round = 0; round < 3; ++round) egLOG_INFO("bench", "frame with {} particles: {:.3f} ms", alive, milliseconds_a_frame(600));
}

BOOST_AUTO_TEST_SUITE_END()
