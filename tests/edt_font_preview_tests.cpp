#include <boost/test/unit_test.hpp>
#include "edt_preview_fixture.hpp"
#include "edt_font_preview_content.h"
#include <snk/scene/scn_text.h>
#include <algorithm>
#include <string>
#include <vector>

// The samples of the font window (#1658) on a preview stage: the texts of its world. No pixels.

namespace {

const res::tag k_font{ "res://fonts/sample.font.desc" };

struct font_preview_fixture : test_util::preview_env
{
	font_preview_fixture()
		: preview_env("edt_font_preview")
	{
	}

	static std::vector<scn::text_component> texts(edt::preview_stage& stage)
	{
		std::vector<scn::text_component> out;
		if (entt::registry* reg = stage.registry()) {
			for (auto [entity, text] : reg->view<scn::text_component>().each()) out.push_back(text);
		}
		return out;
	}
};

}

BOOST_FIXTURE_TEST_SUITE(EdtFontPreview, font_preview_fixture)

BOOST_AUTO_TEST_CASE(TheStageShowsBothPangramsAtTwoSizes_InTheFontOfTheWindow)
{
	edt::font_preview_content content(k_font);
	edt::preview_stage stage(services, content);
	stage.set_sky(false);
	stage.update();
	BOOST_REQUIRE(stage.has_world());
	const std::vector<scn::text_component> shown = texts(stage);
	BOOST_REQUIRE_EQUAL(shown.size(), 2u);
	for (const scn::text_component& text : shown) {
		BOOST_TEST((text.font == k_font));
		BOOST_TEST(text.text.find("quick brown fox") != std::string::npos);
		// "S" of the Russian one, U+0421.
		BOOST_TEST(text.text.starts_with("\xD0\xA1"));
		BOOST_TEST(text.box.x > 0.f);
	}
	BOOST_TEST(shown[0].size != shown[1].size);
	BOOST_TEST(skies(stage).second == 0u);
}

BOOST_AUTO_TEST_CASE(AnotherTextColour_ReachesTheSamples)
{
	edt::font_preview_content content(k_font);
	edt::preview_stage stage(services, content);
	stage.update();
	const glm::vec4 dark{ 0.125f, 0.25f, 0.5f, 1.f };
	content.set_color(dark);
	stage.update();
	const std::vector<scn::text_component> shown = texts(stage);
	BOOST_REQUIRE_EQUAL(shown.size(), 2u);
	BOOST_TEST(std::ranges::all_of(shown, [&](const scn::text_component& text) { return text.color == dark; }));
	BOOST_TEST((content.update() == edt::preview_content::state::unchanged));
}

BOOST_AUTO_TEST_SUITE_END()
