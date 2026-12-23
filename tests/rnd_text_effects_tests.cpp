#include <boost/test/unit_test.hpp>
#include <snk/render/text/rnd_text_effects.h>

#include <limits>
#include <string>
#include <vector>

// What the outline, the glow and the shadow of a text become before they are drawn (#1660).
namespace {

using layer = rnd::text_layer;
constexpr auto k_blend = rnd::text_render_mode::blend;
constexpr auto k_cutout = rnd::text_render_mode::cutout;

rnd::text_effects opaque_effects()
{
	rnd::text_effects effects;
	effects.outline_color = { 1.0f, 0.5f, 0.0f, 1.0f };
	effects.glow_color = { 0.0f, 1.0f, 0.0f, 1.0f };
	effects.shadow_color = { 0.0f, 0.0f, 1.0f, 0.5f };
	return effects;
}

std::vector<layer> layers(const rnd::text_effects& effects, rnd::text_render_mode mode, bool ordered)
{
	const rnd::text_layers found = rnd::layers_of(effects, mode, ordered);
	return { found.begin(), found.end() };
}

}

BOOST_AUTO_TEST_SUITE(TextEffectsTests)

BOOST_AUTO_TEST_CASE(WhatTheFieldDoesNotHold_IsCut_AndSaid)
{
	rnd::text_effects asked = opaque_effects();
	asked.outline_width = 0.1f;
	asked.glow_radius = 0.1f;
	asked.shadow_softness = 0.1f;
	asked.shadow_offset = { 0.5f, -0.5f };
	const rnd::text_effects drawn = rnd::drawable_effects(asked, k_blend, 1.0f);
	const auto tolerance = boost::test_tools::tolerance(1e-4f);
	BOOST_TEST(drawn.outline_width == 0.1f, tolerance);
	BOOST_TEST(drawn.glow_radius == 0.025f, tolerance);
	BOOST_TEST(drawn.shadow_softness == 0.025f, tolerance);
	BOOST_TEST(drawn.shadow_offset.x == rnd::text_shadow_reach);
	BOOST_TEST(drawn.shadow_offset.y == -rnd::text_shadow_reach);
	const std::string said = rnd::cut_effects_text(asked, k_blend);
	for (const char* field : { "glow_radius", "shadow_softness", "shadow_offset" }) {
		BOOST_TEST(said.find(field) != std::string::npos, field << ": " << said);
	}
	// It has neither a glow nor a soft shadow, so only the offset is cut.
	const std::string of_cutout = rnd::cut_effects_text(asked, k_cutout);
	BOOST_TEST(of_cutout.find("glow_radius") == std::string::npos, of_cutout);
	BOOST_TEST(of_cutout.find("shadow_offset") != std::string::npos, of_cutout);
}

BOOST_AUTO_TEST_CASE(WhatJustFits_IsNotSaid)
{
	rnd::text_effects asked = opaque_effects();
	BOOST_TEST(rnd::cut_effects_text(asked, k_blend).empty());
	asked.outline_width = 0.1f;
	asked.glow_radius = 0.025f;
	asked.shadow_offset = { -0.11f, 0.11f };
	BOOST_TEST(rnd::cut_effects_text(asked, k_blend).empty());
}

BOOST_AUTO_TEST_CASE(ANegativeSizeOrNoNumber_IsNoEffect_AndSaid)
{
	for (const float wrong : { -1.0f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity() }) {
		rnd::text_effects asked = opaque_effects();
		asked.outline_width = wrong;
		asked.glow_radius = wrong;
		asked.shadow_softness = wrong;
		BOOST_TEST((layers(rnd::drawable_effects(asked, k_blend, 1.0f), k_blend, true) == std::vector<layer>{ layer::letters }));
		BOOST_TEST(!rnd::cut_effects_text(asked, k_blend).empty());
	}
}

BOOST_AUTO_TEST_CASE(TheColours_ArePremultipliedWithTheTextsOpacity_OrWholeInACutout)
{
	const rnd::text_effects asked = opaque_effects();
	const rnd::text_effects blend = rnd::drawable_effects(asked, k_blend, 0.5f);
	BOOST_TEST((blend.outline_color == glm::vec4{ 0.5f, 0.25f, 0.0f, 0.5f }));
	BOOST_TEST((blend.shadow_color == glm::vec4{ 0.0f, 0.0f, 0.25f, 0.25f }));
	const rnd::text_effects cutout = rnd::drawable_effects(asked, k_cutout, 0.5f);
	BOOST_TEST((cutout.outline_color == asked.outline_color));
	BOOST_TEST((cutout.shadow_color == glm::vec4{ 0.0f, 0.0f, 1.0f, 1.0f }));
}

BOOST_AUTO_TEST_CASE(TheLayers_GoFromTheShadowToTheLetters_OnlyThoseThatShow)
{
	rnd::text_effects asked = opaque_effects();
	const auto drawn = [&](rnd::text_render_mode mode, bool ordered) { return layers(rnd::drawable_effects(asked, mode, 1.0f), mode, ordered); };
	const std::vector<layer> plain{ layer::letters };
	BOOST_TEST((drawn(k_blend, true) == plain));
	BOOST_TEST((drawn(k_blend, false) == plain));
	asked.outline_width = 0.05f;
	asked.glow_radius = 0.05f;
	asked.shadow_offset = { 0.0f, 0.05f };
	BOOST_TEST((drawn(k_blend, true) == std::vector<layer>{ layer::shadow, layer::glow, layer::outline, layer::letters }));
	BOOST_TEST((drawn(k_blend, false) == std::vector<layer>{ layer::all }));
	for (const bool ordered : { false, true }) {
		BOOST_TEST((drawn(k_cutout, ordered) == std::vector<layer>{ layer::shadow, layer::outline, layer::letters }));
	}
	asked.glow_color.a = 0.0f;
	asked.shadow_offset = {};
	BOOST_TEST((drawn(k_blend, true) == std::vector<layer>{ layer::outline, layer::letters }));
}

// The field goes from 0 to 1 over 12 texels, and an em is 48 of them.
BOOST_AUTO_TEST_CASE(TheParameters_AreInTheUnitsOfTheField)
{
	rnd::text_effects asked = opaque_effects();
	asked.outline_width = 0.125f;
	asked.shadow_offset = { 0.0625f, -0.03125f };
	const rnd::text_effects drawn = rnd::drawable_effects(asked, k_blend, 1.0f);
	const rnd::object_params params = rnd::effect_params(drawn, layer::outline);
	BOOST_TEST(params.mask == 0u);
	BOOST_TEST((params.values[0] == drawn.outline_color));
	BOOST_TEST(params.values[3].x == 0.5f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(params.values[3].w == 1.0f);
	const glm::vec4 slice = rnd::effect_slice(drawn, 2048);
	BOOST_TEST(slice.x == 3.0f / 2048.0f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(slice.y == -1.5f / 2048.0f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(slice.z == 1.0f / 12.0f, boost::test_tools::tolerance(1e-5f));
}

BOOST_AUTO_TEST_SUITE_END()
