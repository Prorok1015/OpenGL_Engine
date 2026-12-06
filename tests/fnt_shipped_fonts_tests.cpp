#include <boost/test/unit_test.hpp>

#include "null_engine_fixture.hpp"
#include <snk/font_rasterizer/fnt_font_support.h>
#include <snk/desc/desc_system.h>
#include <snk/render/text/rnd_font_chain.h>

// #1652: the font.desc files the SDK ships (core/res/fonts) through res://, the way the engine reads them.

namespace
{
	struct shipped_fonts_fixture : test_util::null_engine_fixture
	{
		shipped_fonts_fixture()
			: null_engine_fixture(false)
		{
			fnt::register_font_support(resources(), storage.require<desc::desc_system>());
		}

		~shipped_fonts_fixture() { fnt::unregister_font_support(resources()); }

		res::resource_system& resources() { return storage.require<res::resource_system>(); }

		std::shared_ptr<const rnd::font_resource> font(const res::tag& tag)
		{
			auto handle = resources().require_sync<rnd::font_resource>(tag);
			test_util::pump(tasks);
			return handle.is_ready() && !handle.has_error() ? handle.get() : nullptr;
		}
	};
}

BOOST_FIXTURE_TEST_SUITE(FntShippedFonts, shipped_fonts_fixture)

BOOST_AUTO_TEST_CASE(NotoSansRegular_LoadsThroughRes_WithoutAFallback)
{
	const auto regular = font(res::tag{ "res://fonts/NotoSans-Regular.font.desc" });
	BOOST_REQUIRE(regular);
	BOOST_TEST(regular->fallback().empty());
	BOOST_TEST(regular->metrics().glyphs.size() == 3884u);
	BOOST_TEST(regular->metrics().glyph(regular->metrics().glyph_of(U'A'))->advance == 639u);
}

BOOST_AUTO_TEST_CASE(NotoSansBold_FallsBackToRegular_AndTheChainHasBoth)
{
	const res::tag bold_tag{ "res://fonts/NotoSans-Bold.font.desc" };
	const res::tag regular_tag{ "res://fonts/NotoSans-Regular.font.desc" };
	const auto bold = font(bold_tag);
	BOOST_REQUIRE(bold);
	BOOST_REQUIRE_EQUAL(bold->fallback().size(), 1u);
	BOOST_CHECK(bold->fallback()[0] == regular_tag);
	BOOST_TEST(bold->metrics().glyph(bold->metrics().glyph_of(U'A'))->advance == 692u);

	const rnd::font_chain chain = rnd::walk_font_chain(bold_tag, [this](const res::tag& tag) { return font(tag); });
	BOOST_TEST(chain.problems.empty());
	BOOST_REQUIRE_EQUAL(chain.fonts.size(), 2u);
	BOOST_CHECK(chain.fonts[0]->get_tag() == bold_tag);
	BOOST_CHECK(chain.fonts[1]->get_tag() == regular_tag);
}

BOOST_AUTO_TEST_SUITE_END()
