#include <boost/test/unit_test.hpp>
#include "rnd_test_fonts.hpp"
#include "test_scene_env.hpp"
#include <snk/common/ds/ds_store.hpp>
#include <snk/render/text/rnd_text_services.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/scn_text.h>
#include <boost/json.hpp>
#include <entt/entt.hpp>
#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <string_view>

// scn::text_desc, scn::text_component and the public scn::measure_text (US-68-F #1655, EPIC-68 section 4.3). Fonts are
// ".tfont" files read by test_fonts::tfont_adapter on tasks the test runs itself: no FreeType.

namespace {

bool same(float a, float b)
{
	return std::fabs(a - b) <= 1e-5f * std::max(1.0f, std::fabs(b));
}

struct text_fixture : test_util::scene_env
{
	text_fixture()
	{
		rs->registrate_adapter<test_fonts::tfont_adapter>(test_fonts::tfont_adapter::INFO);
		services.construct<rnd::text_services>(*rs);
	}

	~text_fixture()
	{
		services.destruct<rnd::text_services>();
		rs->unregistrate_adapter(test_fonts::tfont_adapter::INFO);
	}

	ds::app_data_storage services;
};

}

BOOST_FIXTURE_TEST_SUITE(ScnTextTests, text_fixture)

BOOST_AUTO_TEST_CASE(TheDesc_SpawnsTheComponent_WithEveryField)
{
	const auto tag = put("text.prefab.desc", R"({"__type":"prefab_desc","__version":5,"children":[
		{"__id":"00000000000000e1","name":"label","components":{
			"text":{"__type":"text_desc","text":"Hi\nthere","font":"memory://t/a.tfont","size":24,
				"color":[1,0.5,0.25,0.75],
				"align_h":"right","align_v":"bottom","box":[300,120],"wrap":"character","overflow":"ellipsis",
				"max_lines":3,"line_spacing":1.25,"render_mode":"cutout","pixel_snap":false}}}]})");
	entt::registry world;
	scn::assemble_prefab(*assembler, world, world.create(), *load<scn::prefab_desc>(tag), "text", tag);
	const auto texts = world.view<scn::text_component>();
	BOOST_REQUIRE_EQUAL(texts.size(), 1u);
	const scn::text_component& text = world.get<scn::text_component>(texts.front());
	BOOST_TEST(text.text == "Hi\nthere");
	BOOST_TEST(text.font.view() == "memory://t/a.tfont");
	BOOST_TEST(text.size == 24.f);
	BOOST_TEST((text.color == glm::vec4{ 1.f, 0.5f, 0.25f, 0.75f }));
	BOOST_TEST((text.align_h == scn::text_align_h::right));
	BOOST_TEST((text.align_v == scn::text_align_v::bottom));
	BOOST_TEST((text.box == glm::vec2{ 300.f, 120.f }));
	BOOST_TEST((text.wrap == scn::text_wrap::character));
	BOOST_TEST((text.overflow == scn::text_overflow::ellipsis));
	BOOST_TEST(text.max_lines == 3u);
	BOOST_TEST(text.line_spacing == 1.25f);
	BOOST_TEST((text.render_mode == scn::text_render_mode::cutout));
	BOOST_TEST(!text.pixel_snap);
}

BOOST_AUTO_TEST_CASE(TheDefaults_OfTheDescAndTheComponent_AreTheSame_AndRoundTrip)
{
	entt::registry world;
	const entt::entity e = world.create();
	scn::assemble_text(world, e, scn::text_desc{}, "text");
	BOOST_TEST((world.get<scn::text_component>(e) == scn::text_component{}));

	const auto created = descs->create_instance(scn::text_desc::__type, res::tag{});
	BOOST_REQUIRE(created);
	boost::json::object written;
	created->serialize(written);
	boost::json::object expected;
	scn::text_desc{}.serialize(expected);
	BOOST_TEST(boost::json::serialize(written) == boost::json::serialize(expected));

	scn::text_desc changed;
	changed.text = "abc";
	changed.wrap = scn::text_wrap::none;
	changed.align_v = scn::text_align_v::middle;
	boost::json::object out;
	changed.serialize(out);
	BOOST_TEST(out.at("wrap").as_string() == "none");
	BOOST_TEST(out.at("align_v").as_string() == "middle");
	scn::text_desc back;
	back.deserialize(*descs, out);
	BOOST_TEST(back.text == "abc");
	BOOST_TEST((back.wrap == scn::text_wrap::none));
	BOOST_TEST((back.align_v == scn::text_align_v::middle));
	BOOST_TEST(back.pixel_snap);
}

BOOST_AUTO_TEST_CASE(MeasureText_IsNotReadyWhileTheFontLoads_ThenGivesItsSize)
{
	const res::tag font = put("a.tfont", "glyph 65 600\nglyph 66 700\n");
	scn::text_component label;
	label.text = "AB";
	label.font = font;
	label.size = 10.f;
	const scn::text_measure loading = scn::measure_text(services, scn::text_measure_request::of(label));
	BOOST_TEST(!loading.ready);
	BOOST_TEST(loading.size.x == 0.f);
	pump();
	const scn::text_measure ready = scn::measure_text(services, scn::text_measure_request::of(label));
	BOOST_TEST(ready.ready);
	BOOST_TEST(same(ready.size.x, 13.f));
	BOOST_TEST(same(ready.size.y, 10.f));
	BOOST_TEST(ready.lines == 1u);
}

BOOST_AUTO_TEST_CASE(TheRequestsEnums_ReachTheLayout)
{
	const res::tag font = put("a.tfont", "glyph 32 250\nglyph 65 600\n");
	scn::text_measure_request request;
	request.text = "AA AA AA";
	request.font = font;
	request.size = 10.f;
	request.box = { 13.f, 0.f };
	(void)scn::measure_text(services, request);
	pump();
	request.wrap = scn::text_wrap::none;
	BOOST_TEST(scn::measure_text(services, request).lines == 1u);
	request.wrap = scn::text_wrap::word;
	BOOST_TEST(scn::measure_text(services, request).lines == 3u);
	request.max_lines = 2;
	request.overflow = scn::text_overflow::ellipsis;
	const scn::text_measure cut = scn::measure_text(services, request);
	BOOST_TEST(cut.lines == 2u);
	BOOST_TEST(cut.truncated);
}

BOOST_AUTO_TEST_CASE(AStorageWithoutTextServices_MeasuresNothing)
{
	ds::app_data_storage empty;
	scn::text_measure_request request;
	request.text = "AB";
	BOOST_TEST(!scn::measure_text(empty, request).ready);
}

// A game module's storage reads the engine's services only through what the engine exposes to it.
BOOST_AUTO_TEST_CASE(AnIsolatedStorage_SeesTheTextServices_OnlyWhenExposed)
{
	const res::tag font = put("a.tfont", "glyph 65 600\n");
	scn::text_measure_request request;
	request.text = "A";
	request.font = font;
	(void)scn::measure_text(services, request);
	pump();

	ds::app_data_storage hidden(&services, ds::app_data_storage::isolated);
	BOOST_TEST(!scn::measure_text(hidden, request).ready);

	ds::app_data_storage exposed(&services, ds::app_data_storage::isolated);
	exposed.expose<rnd::text_services>();
	BOOST_TEST(scn::measure_text(exposed, request).ready);
}

BOOST_AUTO_TEST_CASE(AnEmptyFont_IsTheDefaultFont_AndIsNotWaitedForForever)
{
	BOOST_TEST((scn::default_font(*rs) == rs->engine_file(rnd::k_default_font_file)));
	BOOST_TEST(scn::default_font(*rs).view().ends_with("fonts/NotoSans-Regular.font.desc"));
	scn::text_measure_request request;
	request.text = "AB";
	bool ready = false;
	for (int round = 0; round < 4 && !ready; ++round) {
		ready = scn::measure_text(services, request).ready;
		pump();
	}
	BOOST_TEST(ready);
}

BOOST_AUTO_TEST_SUITE_END()
