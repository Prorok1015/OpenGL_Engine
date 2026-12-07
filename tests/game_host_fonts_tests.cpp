#include <boost/test/unit_test.hpp>

#include "null_engine_fixture.hpp"
#include "game_host_module.h"
#include <snk/common/ds/ds_task_system.hpp>
#include <snk/render/text/rnd_font_resource.h>
#include <snk/render/text/rnd_text_layout.h>
#include <snk/render/text/rnd_text_services.h>
#include <snk/resource/res_system.h>
#include <algorithm>
#include <cstddef>
#include <memory>
#include <memory_resource>
#include <string_view>

// #1721: the shipping host's own module registers font support and the FreeType glyph rasterizer, and takes both away
// in its shutdown, before the engine's render_term destroys text_services (the fixture's teardown here).

#if SNK_HAS_FREETYPE

namespace
{
	const res::tag k_regular{ "res://fonts/NotoSans-Regular.font.desc" };
	const res::tag k_bold{ "res://fonts/NotoSans-Bold.font.desc" };

	struct host_fonts_fixture : test_util::null_engine_fixture
	{
		host_fonts_fixture()
			: null_engine_fixture(false)
		{
			// core_module puts the task_system into the storage; here the fixture owns it, so the storage only refers to it.
			storage.attach(std::shared_ptr<ds::task_system>(std::shared_ptr<void>{}, &tasks));
			module.register_services(storage);
			module.initialize_services(storage);
		}

		~host_fonts_fixture()
		{
			if (!m_shut_down) {
				shutdown();
			}
			storage.destruct<ds::task_system>();
		}

		void shutdown()
		{
			module.shutdown_services(storage);
			m_shut_down = true;
		}

		rnd::text_services& text() { return storage.require<rnd::text_services>(); }
		res::resource_system& resources() { return storage.require<res::resource_system>(); }

		bool loads_as_font(const res::tag& tag)
		{
			auto handle = resources().require_sync<rnd::font_resource>(tag);
			test_util::pump(tasks);
			return handle.is_ready() && !handle.has_error() && handle.get() != nullptr;
		}

		std::shared_ptr<const rnd::text_layout> ready_layout(std::string_view chars)
		{
			rnd::text_request request;
			request.text = chars;
			request.size = 16.0f;
			std::shared_ptr<const rnd::text_layout> out;
			for (int round = 0; round < 6; ++round) {
				out = text().layout(k_regular, request, std::pmr::get_default_resource());
				if (out->run.status == rnd::layout_status::ok) {
					break;
				}
				test_util::pump(tasks);
			}
			BOOST_REQUIRE(out->run.status == rnd::layout_status::ok);
			BOOST_REQUIRE(out->run.quads.size() == chars.size());
			return out;
		}

		std::size_t cells(const rnd::text_layout& laid_out)
		{
			return static_cast<std::size_t>(std::ranges::count_if(laid_out.run.quads,
				[&](const rnd::glyph_quad& quad) { return text().glyph(laid_out, quad) != nullptr; }));
		}

		snk::game_host::game_host_module module;

	private:
		bool m_shut_down = false;
	};
}

BOOST_FIXTURE_TEST_SUITE(GameHostFonts, host_fonts_fixture)

BOOST_AUTO_TEST_CASE(AfterInitialize_AFontDescLoads_AndItsGlyphsAreRasterizedOnTheTaskSystem)
{
	BOOST_TEST(loads_as_font(k_regular));
	const auto laid_out = ready_layout("AB");
	text().request_glyphs(*laid_out);
	text().tick();
	BOOST_TEST(cells(*laid_out) == 0u);
	// The worker port: rasterized on the compute lane, placed by the done on the main queue.
	test_util::pump(tasks);
	BOOST_TEST(cells(*laid_out) == 2u);
	BOOST_TEST(text().problems().empty());
}

// The rasterizer goes before font support in shutdown_services; the test pins what each step leaves behind: a batch in
// flight is dropped and later requests wait (no rasterizer), and a font.desc no longer loads (no adapter), while
// text_services, which render_term destroys after the module, is still there and still holds the loaded font.
BOOST_AUTO_TEST_CASE(AfterShutdown_TheBatchInFlightIsDropped_RequestsWait_AndAFontDescNoLongerLoads)
{
	const auto in_flight = ready_layout("AB");
	const auto later = ready_layout("CD");
	text().request_glyphs(*in_flight);
	text().tick();

	shutdown();
	BOOST_REQUIRE(storage.has_value<rnd::text_services>());
	test_util::pump(tasks);
	text().tick();
	text().request_glyphs(*later);
	text().tick();
	test_util::pump(tasks);
	text().tick();
	BOOST_TEST(cells(*in_flight) == 0u);
	BOOST_TEST(cells(*later) == 0u);
	BOOST_TEST(text().problems().empty());

	BOOST_TEST(!loads_as_font(k_bold));
}

BOOST_AUTO_TEST_SUITE_END()

#endif
