#include <boost/test/unit_test.hpp>
#include <snk/common/logger/engine_log.h>
#include <snk/scene/scn_particle_emitter.h>
#include <snk/scene/scn_particle_quads.h>

#include <chrono>
#include <vector>

// What a frame of 20 000 particles costs on one core: the step, and the size and colour each vertex is built from. Disabled
// by default: run it by name in an optimized build (unit_tests --run_test=ScnParticleEmitterBench), report only.

namespace tt = boost::unit_test;

BOOST_AUTO_TEST_SUITE(ScnParticleEmitterBench, * tt::disabled())

BOOST_AUTO_TEST_CASE(TwentyThousandParticles)
{
	using namespace scn::particles;
	emitter_params params;
	params.rate = 2000.f;
	params.max_particles = 1000;
	params.shape = emitter_shape::cone;
	params.speed = { 1.f, 3.f };
	params.lifetime = { 1.f, 2.f };
	params.gravity = { 0.f, -9.8f, 0.f };
	params.prewarm = 2.f;
	std::vector<emitter> emitters(20);

	constexpr int k_frames = 600;
	float kept = 0.f;
	std::size_t simulated = 0;
	const auto frame = [&] {
		std::size_t alive = 0;
		for (const emitter& each : emitters) alive += each.living().size();
		std::size_t budget = k_default_max_alive - (std::min<std::size_t>)(alive, k_default_max_alive);
		for (emitter& each : emitters) {
			each.advance(params, 1.f / 60.f, glm::mat4{ 1.f }, budget);
			for (const particle& one : each.living()) kept += size_of(params, one) + color_of(params, one).a;
			simulated += each.living().size();
		}
	};
	frame();
	simulated = 0;
	const auto started = std::chrono::steady_clock::now();
	for (int i = 0; i < k_frames; ++i) frame();
	const std::chrono::duration<double, std::milli> took = std::chrono::steady_clock::now() - started;

	egLOG_INFO("bench", "particles: {} a frame, {:.3f} ms a frame (checksum {:.1f})", simulated / k_frames, took.count() / k_frames, kept);
	BOOST_TEST(simulated / k_frames > 10000u);
}

// The step and the vertices together, what a frame of one camera costs; the goal is 1-2 ms for 20 000 on one core.
BOOST_AUTO_TEST_CASE(TwentyThousandParticlesWithTheirQuads)
{
	using namespace scn::particles;
	emitter_params params;
	params.rate = 2000.f;
	params.max_particles = 1000;
	params.shape = emitter_shape::cone;
	params.speed = { 1.f, 3.f };
	params.lifetime = { 1.f, 2.f };
	params.gravity = { 0.f, -9.8f, 0.f };
	params.prewarm = 2.f;
	std::vector<emitter> emitters(20);
	std::pmr::vector<rnd::stream_quad> quads;

	constexpr int k_frames = 600;
	std::size_t built = 0;
	const auto frame = [&] {
		std::size_t alive = 0;
		for (const emitter& each : emitters) alive += each.living().size();
		std::size_t budget = k_default_max_alive - (std::min<std::size_t>)(alive, k_default_max_alive);
		quads.clear();
		for (emitter& each : emitters) {
			each.advance(params, 1.f / 60.f, glm::mat4{ 1.f }, budget);
			build_quads(params, each.living(), glm::mat4{ 1.f }, { 1.f, 0.f, 0.f }, { 0.f, 1.f, 0.f }, quads);
		}
		built += quads.size();
	};
	frame();
	built = 0;
	const auto started = std::chrono::steady_clock::now();
	for (int i = 0; i < k_frames; ++i) frame();
	const std::chrono::duration<double, std::milli> took = std::chrono::steady_clock::now() - started;

	egLOG_INFO("bench", "particles with quads: {} a frame, {:.3f} ms a frame", built / k_frames, took.count() / k_frames);
	BOOST_TEST(built / k_frames > 10000u);
}

BOOST_AUTO_TEST_SUITE_END()
