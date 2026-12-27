#include <boost/test/unit_test.hpp>
#include "edt_particle_preview.h"
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_particles.h>
#include <snk/scene/scn_particle_system.h>

#include <entt/entt.hpp>

namespace
{
	entt::entity emitter_node(entt::registry& world)
	{
		const entt::entity e = world.create();
		world.emplace<scn::particle_emitter>(e);
		return e;
	}

	bool previewed(const entt::registry& world, entt::entity e)
	{
		const auto* runtime = world.try_get<scn::particle_runtime>(e);
		return runtime && runtime->preview;
	}
}

BOOST_AUTO_TEST_SUITE(EdtParticlePreview)

BOOST_AUTO_TEST_CASE(TheSelectedNodeAndItsChildrenPlay_TheOthersRest)
{
	entt::registry world;
	const entt::entity group = world.create();
	const entt::entity child = emitter_node(world);
	const entt::entity other = emitter_node(world);
	world.emplace<scn::children_component>(group).children.push_back(child);

	edt::preview_particles(world, group);
	BOOST_TEST(previewed(world, child));
	BOOST_TEST(!previewed(world, other));

	world.get<scn::particle_runtime>(child).paused = true;
	edt::preview_particles(world, other);
	BOOST_TEST(!previewed(world, child));
	BOOST_TEST(!world.get<scn::particle_runtime>(child).paused);
	BOOST_TEST(previewed(world, other));

	// A node without emitters in it changes nothing but that the earlier preview ends.
	edt::preview_particles(world, group);
	edt::preview_particles(world, world.create());
	BOOST_TEST(!previewed(world, child));
	BOOST_TEST(!previewed(world, other));
}

BOOST_AUTO_TEST_CASE(AStartFieldChanged_BeginsTheEmissionAgain_ALookFieldDoesNot)
{
	entt::registry world;
	const entt::entity e = emitter_node(world);
	edt::preview_particles(world, e);
	auto& runtime = world.get<scn::particle_runtime>(e);
	std::size_t budget = 100;
	runtime.started_with = world.get<scn::particle_emitter>(e);
	runtime.emitter.advance(scn::params_of(runtime.started_with), 0.5f, glm::mat4{ 1.f }, budget);
	const std::size_t alive = runtime.emitter.living().size();
	BOOST_REQUIRE(alive > 0u);

	world.get<scn::particle_emitter>(e).color_start = glm::vec4{ 0.f };
	edt::preview_particles(world, e);
	BOOST_TEST(runtime.emitter.living().size() == alive);

	world.get<scn::particle_emitter>(e).seed = 5;
	edt::preview_particles(world, e);
	BOOST_TEST(runtime.emitter.living().empty());
}

BOOST_AUTO_TEST_SUITE_END()
