#include <boost/test/unit_test.hpp>
#include "field_debug.h"
#include "rnd_pipeline_call_fixture.hpp"
#include <snk/ecs/ecs_system.h>
#include <snk/render/rnd_extractor_interface.h>
#include <snk/render/rnd_frame_assembler.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>

#include <cstddef>
#include <memory>
#include <memory_resource>
#include <vector>

// The sandbox's debug draw level (#566): it loads, and its system draws the field, the walker and its way.

BOOST_AUTO_TEST_SUITE(SandboxDebugDrawTests)

BOOST_AUTO_TEST_CASE(TheLevel_DrawsTheFieldTheWalkerAndItsWay)
{
	struct line_probe final : rnd::extractor_interface
	{
		std::size_t over = 0;
		std::size_t tested = 0;
		void extract(rnd::frame_context& context) override
		{
			over = tested = 0;
			for (const rnd::render_packet_t& packet : context.data.require<std::pmr::vector<rnd::render_packet_t>>()) {
				over += packet.debug_draws.lines.size();
				tested += packet.debug_draws.depth_tested.size();
			}
		}
	};
	test_util::render_scene_fixture fx;
	sandbox::register_field_debug_system(fx.storage.require<ecs::system_factory>());
	const auto probe = std::make_shared<line_probe>();
	fx.storage.require<rnd::frame_assembler>().add_extractor(probe);
	auto& levels = fx.storage.require<scn::context_manager>();
	BOOST_REQUIRE(levels.load_level(res::tag::make("levels/debug_draw.desc")));
	levels.level_set().set_mode(ecs::run_mode::play);
	test_util::pump(fx.tasks);
	BOOST_REQUIRE_EQUAL(fx.run_frames(3), 3);

	// 11 and 9 rules; the capsule's 132 lines and the arrow's 5.
	BOOST_TEST(probe->tested == 20u);
	BOOST_TEST(probe->over == 137u);
}

BOOST_AUTO_TEST_SUITE_END()
