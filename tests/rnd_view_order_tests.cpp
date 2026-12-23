#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include <snk/render/rnd_render_system.h>
#include <snk/render/rnd_view_order.h>
#include <snk/render/texture/rnd_texture_manager.h>

#include <algorithm>
#include <initializer_list>
#include <memory_resource>
#include <string_view>
#include <vector>

// Views that show what other views draw come after them (EPIC-85 section 3.1, #1624).

namespace
{
	struct view_order_fixture : test_util::null_engine_fixture
	{
		rnd::texture_manager& textures() { return storage.require<rnd::render_system>().get_texture_manager(); }

		static res::tag texture(std::string_view name) { return res::tag(res::tag::memory, name); }

		// A view that draws into `output` (empty: the window) and shows the textures of `shown`.
		void add(int layer, std::string_view output, std::initializer_list<std::string_view> shown = {})
		{
			rnd::render_packet_t& packet = packets.emplace_back();
			packet.camera.render_priority = layer;
			if (!output.empty()) {
				packet.camera.color_targets.push_back(texture(output));
				textures().reserve(texture(output));
			}
			for (const std::string_view name : shown) {
				rnd::per_draw_params own;
				own.texture = textures().reserve(texture(name));
				packet.per_draw.push_back(own);
			}
		}

		std::vector<std::size_t> drawn()
		{
			rnd::view_order order(packets, textures());
			std::vector<std::size_t> out;
			finished.clear();
			for (std::size_t i = 0; i < packets.size(); ++i) {
				order.draw(i, [&](std::size_t packet) {
					out.push_back(packet);
					if (std::ranges::find(broken, packet) == broken.end()) order.set_drawn(packet);
					if (order.finished_texture(packet).is_valid()) finished.push_back(packet);
				});
			}
			cycles.assign(order.cycles().begin(), order.cycles().end());
			return out;
		}

		void expect(std::vector<std::size_t> wanted)
		{
			BOOST_TEST(drawn() == wanted, boost::test_tools::per_element());
		}

		std::pmr::vector<rnd::render_packet_t> packets;
		std::vector<rnd::view_order::cycle> cycles;
		// The packets after which a texture is finished.
		std::vector<std::size_t> finished;
		// The packets that draw nothing.
		std::vector<std::size_t> broken;
	};
}

BOOST_FIXTURE_TEST_SUITE(RndViewOrderTests, view_order_fixture)

BOOST_AUTO_TEST_CASE(WithoutShownTextures_TheOrderIsThePackets)
{
	add(0, "");
	add(0, "a");
	add(1, "");
	expect({ 0, 1, 2 });
}

BOOST_AUTO_TEST_CASE(AWriterOfAHigherLayer_ComesBeforeItsConsumer)
{
	add(0, "", { "a" });
	add(1, "b");
	add(2, "a");
	expect({ 2, 0, 1 });
}

BOOST_AUTO_TEST_CASE(AChain_IsDrawnFromItsEnd)
{
	add(0, "", { "a" });
	add(1, "a", { "b" });
	add(2, "b");
	expect({ 2, 1, 0 });
}

BOOST_AUTO_TEST_CASE(TheWritersOfOneTexture_KeepTheirOrder)
{
	add(0, "", { "a" });
	add(1, "a");
	add(1, "a");
	add(3, "a");
	expect({ 1, 2, 3, 0 });
}

// Between the two window layers the writer would take the depth the second one loads.
BOOST_AUTO_TEST_CASE(WhatAHigherLayerOfTheWindowShows_IsDrawnBeforeItsLowestLayer)
{
	add(0, "");
	add(1, "", { "a" });
	add(2, "a");
	expect({ 2, 0, 1 });
}

// A picture laid over a view is shown by it as the texture of a draw is (#1625).
BOOST_AUTO_TEST_CASE(TheTextureOfAnOverlay_IsDrawnBeforeTheViewItLiesOver)
{
	add(0, "");
	add(5, "hud");
	rnd::view_overlay overlay;
	overlay.texture = textures().id_of(texture("hud"));
	packets[0].overlays.push_back(overlay);
	expect({ 1, 0 });
}

BOOST_AUTO_TEST_CASE(TexturesThatShowEachOther_AreDrawnOnceAndReported)
{
	add(0, "a", { "b" });
	add(0, "b", { "a" });
	add(1, "", { "a" });
	expect({ 1, 0, 2 });
	BOOST_REQUIRE_EQUAL(cycles.size(), 1u);
	BOOST_TEST(cycles[0].consumer == 1u);
	BOOST_TEST(cycles[0].shown == 0u);
}

BOOST_AUTO_TEST_CASE(ATextureThatShowsItself_IsNoReasonToWait)
{
	add(0, "a", { "a" });
	expect({ 0 });
	BOOST_TEST(cycles.empty());
}

BOOST_AUTO_TEST_CASE(ATextureIsFinished_AfterTheLastViewThatDrawsIntoIt)
{
	add(0, "", { "a" });
	add(1, "a");
	add(2, "b");
	add(3, "a");
	add(4, "");
	expect({ 1, 3, 0, 2, 4 });
	std::vector<std::size_t> wanted{ 3, 2 };
	BOOST_TEST(finished == wanted, boost::test_tools::per_element());

	// The last view of 'a' draws nothing, the one before it did; nothing draws into 'b'.
	broken = { 3, 2 };
	expect({ 1, 3, 0, 2, 4 });
	wanted = { 3 };
	BOOST_TEST(finished == wanted, boost::test_tools::per_element());
	broken = { 1, 2, 3 };
	expect({ 1, 3, 0, 2, 4 });
	BOOST_TEST(finished.empty());
}

BOOST_AUTO_TEST_SUITE_END()
