#include <boost/test/unit_test.hpp>

#include "null_engine_fixture.hpp"
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_particles.h>

#include <chrono>
#include <format>
#include <string>
#include <string_view>

// #2040: the engine's particle effects (core/res/particles), used as a project uses them, through engine://particles/.

namespace
{
	struct particle_prefab_fixture : test_util::null_engine_fixture
	{
		particle_prefab_fixture()
			: null_engine_fixture(true, [](res::resource_system& resources) {
				test_util::mount_dir(resources.registrate_resolver<test_util::ram_resolver>(res::tag::engine),
					SNK_CORE_RES_DIR, res::tag::engine);
			})
		{}

		entt::registry& load_effects()
		{
			std::string nodes;
			for (const std::string_view name : { "sparks", "smoke", "firework" }) {
				nodes += std::format(R"({}{{"name":"{}","components":{{"ref":"engine://particles/{}.prefab.desc"}}}})",
					nodes.empty() ? "" : ",", name, name);
			}
			const res::tag tag{ res::tag::memory, "effects/level.desc" };
			BOOST_REQUIRE(storage.require<res::resource_system>().store(tag, test_util::to_bytes(std::format(
				R"({{"__type":"level_desc","__version":2,"name":"effects","worlds":[{{"__type":"world_desc","__version":6,"name":"fx",)"
				R"("systems":["scn::transform_system"],"children":[{}]}}]}})", nodes))));
			auto& levels = storage.require<scn::context_manager>();
			BOOST_REQUIRE(levels.load_level(tag));
			levels.level_set().set_mode(ecs::run_mode::play);
			auto& reg = levels.level_set().get("fx").state();
			test_util::pump(tasks);
			// A second and a half of simulated time: the frames of the app take what the machine takes.
			for (int frame = 0; frame < 90; ++frame) levels.level_set().update(std::chrono::duration<float>{ 1.f / 60.f });
			return reg;
		}

		static entt::entity node(const entt::registry& reg, std::string_view name)
		{
			const entt::entity found = scn::find_node(reg, reg.view<scn::world_root_component>().front(), name);
			BOOST_REQUIRE_MESSAGE(found != entt::entity{ entt::null }, "no node " << name);
			return found;
		}
	};
}

BOOST_FIXTURE_TEST_SUITE(ParticlePrefabTests, particle_prefab_fixture)

BOOST_AUTO_TEST_CASE(EveryEffect_IsAnEmitterWithLiveParticlesInPlay)
{
	auto& reg = load_effects();
	for (const std::string_view name : { "sparks", "smoke", "firework" }) {
		BOOST_TEST_CONTEXT(name) {
			const auto* runtime = reg.try_get<scn::particle_runtime>(node(reg, name));
			BOOST_REQUIRE(runtime);
			BOOST_TEST(!runtime->emitter.living().empty());
			BOOST_TEST(runtime->emitter.refused() == 0u);
		}
	}
	BOOST_TEST((reg.get<scn::particle_emitter>(node(reg, "sparks")).blend == scn::particles::blend_mode::additive));
	BOOST_TEST((reg.get<scn::particle_emitter>(node(reg, "smoke")).blend == scn::particles::blend_mode::alpha));
}

BOOST_AUTO_TEST_SUITE_END()
