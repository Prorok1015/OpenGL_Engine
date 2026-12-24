// As the module of a shipping game is built (snk_add_game_host(... SHIPPING), #566); before any include of the header.
#define SNK_DEBUG_DRAW 0
#include <snk/scene/scn_debug_draw.h>

#include <boost/test/unit_test.hpp>
#include "rnd_pipeline_call_fixture.hpp"
#include <snk/render/rnd_extractor_interface.h>
#include <snk/render/rnd_frame_assembler.h>

#include <cstddef>
#include <memory>
#include <memory_resource>
#include <vector>

BOOST_AUTO_TEST_SUITE(ScnDebugDrawOffTests)

// The engine with the real functions is in the same program: a call that the linker gave to it would draw.
BOOST_AUTO_TEST_CASE(EveryCallOfAShippingModule_DrawsNothing)
{
	namespace dd = scn::debug_draw;
	struct item_probe final : rnd::extractor_interface
	{
		std::size_t packets = 0;
		std::size_t items = 0;
		void extract(rnd::frame_context& context) override
		{
			for (const rnd::render_packet_t& packet : context.data.require<std::pmr::vector<rnd::render_packet_t>>()) {
				++packets;
				items += packet.debug_draws.lines.size() + packet.debug_draws.depth_tested.size() + packet.debug_draws.glyphs.size();
			}
		}
	};
	test_util::render_scene_fixture fx(false);
	auto& world = fx.add_world("shipping");
	fx.add_camera(world, 0, { 0, 0, 64, 64 }, res::tag(res::tag::memory, "__debug_draw_off_rt"));
	const auto probe = std::make_shared<item_probe>();
	fx.storage.require<rnd::frame_assembler>().add_extractor(probe);

	const glm::vec3 from{ 0.f, 0.f, -5.f };
	const glm::vec3 to{ 1.f, 0.f, -5.f };
	const dd::style look{ .seconds = 1e6f };
	const entt::registry& reg = world.state();
	BOOST_TEST(!dd::enabled(reg));
	dd::line(reg, from, to, look);
	dd::arrow(reg, from, to, look);
	dd::path(reg, std::vector{ from, to }, look);
	dd::shape(reg, scn::shape::make_sphere(from, 1.f), look);
	dd::grid(reg, from, to, to, { 2, 2 }, look);
	dd::text(reg, from, "text", look);
	BOOST_REQUIRE_EQUAL(fx.run_frames(2), 2);
	BOOST_TEST(probe->packets > 0u);
	BOOST_TEST(probe->items == 0u);
}

BOOST_AUTO_TEST_SUITE_END()
