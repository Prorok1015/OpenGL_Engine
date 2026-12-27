#include <boost/test/unit_test.hpp>
#include <snk/scene/scn_particles.h>
#include <snk/scene/scn_particle_system.h>
#include <snk/scene/scn_particle_quads.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_time.h>

#include <entt/entt.hpp>

#include <cstddef>

namespace
{
	struct particle_world
	{
		entt::registry reg;

		particle_world() { reg.ctx().emplace<scn::delta_time>(scn::delta_time{ 0.1f }); }

		entt::entity add(const scn::particle_emitter& emitter, glm::vec3 at = {})
		{
			const entt::entity e = reg.create();
			auto& transform = reg.emplace<scn::world_transform>(e);
			transform.world[3] = glm::vec4{ at, 1.f };
			reg.emplace<scn::particle_emitter>(e, emitter);
			return e;
		}

		void advance()
		{
			std::size_t budget = scn::particle_budget(scn::living_particles(reg));
			scn::advance_particles(reg, budget);
		}

		std::size_t alive(entt::entity e) const { return reg.get<scn::particle_runtime>(e).emitter.living().size(); }
	};

	scn::particle_emitter still(std::uint32_t burst)
	{
		scn::particle_emitter out;
		out.rate = 0.f;
		out.burst = burst;
		out.loop = false;
		out.lifetime = { 10.f, 10.f };
		out.speed = { 0.f, 0.f };
		return out;
	}
}

BOOST_AUTO_TEST_SUITE(ScnParticleSystem)

BOOST_AUTO_TEST_CASE(AnEmitterGetsARuntime_AndItsParticlesAreBornAtTheNode)
{
	particle_world world;
	const entt::entity e = world.add(still(3), { 1.f, 2.f, 3.f });

	world.advance();

	BOOST_REQUIRE_EQUAL(world.alive(e), 3u);
	BOOST_TEST(world.reg.get<scn::particle_runtime>(e).emitter.living()[0].position.y == 2.f);
}

BOOST_AUTO_TEST_CASE(ParticlesThatFollowTheNode_LiveInItsSpace)
{
	particle_world world;
	scn::particle_emitter emitter = still(1);
	emitter.follow_node = true;
	const entt::entity e = world.add(emitter, { 1.f, 2.f, 3.f });

	world.advance();

	BOOST_REQUIRE_EQUAL(world.alive(e), 1u);
	BOOST_TEST(world.reg.get<scn::particle_runtime>(e).emitter.living()[0].position.y == 0.f);
}

BOOST_AUTO_TEST_CASE(ARemovedEmitter_TakesItsRuntimeAway)
{
	particle_world world;
	const entt::entity e = world.add(still(2));
	world.advance();

	world.reg.remove<scn::particle_emitter>(e);
	world.advance();

	BOOST_TEST(!world.reg.all_of<scn::particle_runtime>(e));
}

BOOST_AUTO_TEST_CASE(AWorldHoldsNoMoreThanItsBudget)
{
	particle_world world;
	scn::particle_emitter emitter = still(10000);
	emitter.max_particles = 10000;
	const entt::entity first = world.add(emitter);
	const entt::entity second = world.add(emitter);
	const entt::entity third = world.add(emitter);

	world.advance();
	world.advance();

	BOOST_TEST(world.alive(first) + world.alive(second) + world.alive(third) == scn::particles::k_default_max_alive);
}

BOOST_AUTO_TEST_CASE(InEdit_OnlyAPreviewedEmitterPlays)
{
	particle_world world;
	world.reg.ctx().emplace<scn::world_run_mode>(scn::world_run_mode{ ecs::run_mode::edit });
	const entt::entity still_one = world.add(still(3));
	const entt::entity shown = world.add(still(3));
	world.reg.emplace<scn::particle_runtime>(shown).preview = true;

	world.advance();

	BOOST_TEST(world.alive(still_one) == 0u);
	BOOST_TEST(world.alive(shown) == 3u);

	world.reg.get<scn::particle_runtime>(shown).preview = false;
	world.advance();

	BOOST_TEST(world.alive(shown) == 0u);
}

BOOST_AUTO_TEST_CASE(AQuadFacesTheCamera_AndItsBoxHoldsItsCorners)
{
	scn::particles::emitter_params params;
	params.appearance.size_start = params.appearance.size_end = 2.f;
	params.appearance.color_start = params.appearance.color_end = glm::vec4{ 1.f, 0.f, 0.f, 0.5f };
	const scn::particles::particle one{ .position = { 1.f, 0.f, 0.f }, .lifetime = 1.f };
	std::pmr::vector<rnd::stream_quad> quads;

	scn::particles::build_quads(params, { &one, 1 }, glm::mat4{ 1.f }, { 0.f, 0.f, -1.f }, { 0.f, 1.f, 0.f }, quads);
	const ds::aabb3 box = scn::particles::bounds_of(params, { &one, 1 }, glm::mat4{ 1.f });

	BOOST_REQUIRE_EQUAL(quads.size(), 1u);
	BOOST_TEST(quads[0][0].position.z == 1.f);
	BOOST_TEST(quads[0][2].position.z == -1.f);
	BOOST_TEST(quads[0][2].position.y == 1.f);
	// Premultiplied, red in the lowest byte.
	BOOST_TEST((quads[0][0].color & 0xffu) == 128u);
	BOOST_TEST((quads[0][0].color >> 24u) == 128u);
	for (const rnd::stream_vertex& corner : quads[0]) BOOST_TEST(ds::contains(box, corner.position));
}

BOOST_AUTO_TEST_SUITE_END()
