#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include <snk/desc/desc_schema.h>
#include <snk/scene/scn_timeline_player.h>
#include <snk/scene/scn_timeline_player_desc.h>
#include <boost/json.hpp>
#include <algorithm>
#include <memory>
#include <string>
#include <vector>

// timeline_player_desc (#1539): the authored part of scn::timeline_player, what its spawner and its hot reload patcher
// make of it, and that neither the time nor the preview is a field of it.

namespace json = boost::json;

namespace {

std::shared_ptr<scn::timeline_player_desc> make_player_desc(test_util::scene_env& env, const json::object& fields = {})
{
	auto made = std::dynamic_pointer_cast<scn::timeline_player_desc>(
		env.descs->create_instance(scn::timeline_player_desc::__type, test_util::scene_env::tag_of("player.desc")));
	if (made && !fields.empty()) made->deserialize(*env.descs, fields);
	return made;
}

json::object ser(const desc::desc_base& desc)
{
	json::object out;
	desc.serialize(out);
	return out;
}

}

BOOST_FIXTURE_TEST_SUITE(ScnTimelinePlayerDescTests, test_util::scene_env)

BOOST_AUTO_TEST_CASE(Defaults_PlayAtSpeedOne_WithNoClip)
{
	const auto desc = make_player_desc(*this);
	BOOST_REQUIRE(desc);
	BOOST_TEST(!desc->clip.is_valid());
	BOOST_TEST(desc->playing);
	BOOST_TEST(!desc->paused);
	BOOST_TEST(desc->speed == 1.f);
	BOOST_TEST(!desc->unscaled);
	const json::object written = ser(*desc);
	BOOST_TEST(!written.contains("clip"));
	BOOST_TEST(!written.contains("time"));
	BOOST_TEST(!written.contains("preview"));
}

BOOST_AUTO_TEST_CASE(TheSchema_HasTheAuthoredFieldsOnly_AndIsAddableAsAComponent)
{
	const desc::type_schema* schema = descs->find_schema(scn::timeline_player_desc::__type);
	BOOST_REQUIRE(schema);
	std::vector<std::string> keys;
	for (const auto& field : schema->fields) keys.push_back(field.key);
	const std::vector<std::string> expected{ "/clip", "/playing", "/paused", "/speed", "/unscaled" };
	BOOST_TEST(keys == expected, boost::test_tools::per_element());
	const auto components = descs->get_component_type_names();
	BOOST_TEST((std::find(components.begin(), components.end(), "timeline_player_desc") != components.end()));
}

BOOST_AUTO_TEST_CASE(AJsonRoundTrip_KeepsEveryField)
{
	const json::object fields = json::parse(R"({"clip":"res://flip.anim.desc","playing":false,"paused":true,"speed":-0.5,"unscaled":true})").as_object();
	const auto desc = make_player_desc(*this, fields);
	BOOST_REQUIRE(desc);
	BOOST_TEST(desc->clip.string() == "res://flip.anim.desc");
	BOOST_TEST(!desc->playing);
	BOOST_TEST(desc->paused);
	BOOST_TEST(desc->speed == -0.5f);
	BOOST_TEST(desc->unscaled);

	const json::object written = ser(*desc);
	const auto again = make_player_desc(*this, written);
	BOOST_REQUIRE(again);
	BOOST_TEST(json::serialize(ser(*again)) == json::serialize(written));
	BOOST_TEST(written.at("clip").as_string() == "res://flip.anim.desc");
}

BOOST_AUTO_TEST_CASE(TheSpawner_MakesAPlayerAtTimeZero_WithPreviewOff_AndNoRuntime)
{
	entt::registry reg;
	const entt::entity e = reg.create();
	const auto desc = make_player_desc(*this, json::parse(R"({"clip":"res://flip.anim.desc","speed":2.0,"unscaled":true})").as_object());
	BOOST_REQUIRE(desc);
	assembler->spawn_from_desc(reg, e, *desc, "player");
	BOOST_REQUIRE(reg.all_of<scn::timeline_player>(e));
	const auto& player = reg.get<scn::timeline_player>(e);
	BOOST_TEST(player.clip.string() == "res://flip.anim.desc");
	BOOST_TEST(player.playing);
	BOOST_TEST(!player.paused);
	BOOST_TEST(player.speed == 2.f);
	BOOST_TEST(player.unscaled);
	BOOST_TEST(player.time == 0.0);
	BOOST_TEST(!player.preview);
	BOOST_TEST(!player.runtime);

	// A player spawned again over one that previewed (a rebuild): the preview is off again.
	reg.get<scn::timeline_player>(e).preview = true;
	reg.get<scn::timeline_player>(e).time = 0.75;
	assembler->spawn_from_desc(reg, e, *desc, "player");
	BOOST_TEST(!reg.get<scn::timeline_player>(e).preview);
	BOOST_TEST(reg.get<scn::timeline_player>(e).time == 0.0);
}

BOOST_AUTO_TEST_CASE(AHotReload_OfTheSameClip_KeepsTheTimeAndPreview_AnotherClipStartsAtZero)
{
	const res::tag source = put("player.desc", R"({"__type":"timeline_player_desc","clip":"res://flip.anim.desc"})");
	auto handle = require_loaded<desc::desc_base>(source);
	BOOST_REQUIRE(handle.is_ready());
	entt::registry reg;
	const entt::entity e = reg.create();
	assembler->assemble_and_apply(reg, e, "", handle, json::object{}, "player");
	BOOST_REQUIRE(reg.all_of<scn::timeline_player>(e));
	reg.get<scn::timeline_player>(e).time = 0.5;
	reg.get<scn::timeline_player>(e).preview = true;

	// The file changed, the clip did not: the player there takes the new fields and keeps its time and preview.
	const auto same_clip = make_player_desc(*this, json::parse(R"({"clip":"res://flip.anim.desc","speed":3.0,"paused":true})").as_object());
	const scn::ecs_assembler::spawner_pair* spawner = assembler->find_spawner(scn::timeline_player_desc::__type);
	BOOST_REQUIRE(spawner);
	BOOST_REQUIRE(spawner->patch);
	spawner->patch(reg, e, *same_clip);
	{
		const auto& player = reg.get<scn::timeline_player>(e);
		BOOST_TEST(player.speed == 3.f);
		BOOST_TEST(player.paused);
		BOOST_TEST(player.time == 0.5);
		BOOST_TEST(player.preview);
	}

	// Through the assembler's hot reload path, the same.
	assembler->assemble_and_apply(reg, e, "", handle, json::object{}, "player", true);
	BOOST_TEST(reg.get<scn::timeline_player>(e).time == 0.5);
	BOOST_TEST(reg.get<scn::timeline_player>(e).preview);
	BOOST_TEST(reg.get<scn::timeline_player>(e).speed == 1.f);

	// Another clip starts at its time 0; the preview stays the editor's.
	const auto other_clip = make_player_desc(*this, json::parse(R"({"clip":"res://other.anim.desc"})").as_object());
	spawner->patch(reg, e, *other_clip);
	const auto& player = reg.get<scn::timeline_player>(e);
	BOOST_TEST(player.clip.string() == "res://other.anim.desc");
	BOOST_TEST(player.time == 0.0);
	BOOST_TEST(player.preview);
}

BOOST_AUTO_TEST_CASE(APatchWithoutAPlayer_SpawnsOne)
{
	entt::registry reg;
	const entt::entity e = reg.create();
	const auto desc = make_player_desc(*this, json::parse(R"({"clip":"res://flip.anim.desc"})").as_object());
	scn::patch_timeline_player(reg, e, *desc);
	BOOST_REQUIRE(reg.all_of<scn::timeline_player>(e));
	BOOST_TEST(!reg.get<scn::timeline_player>(e).preview);
}

BOOST_AUTO_TEST_SUITE_END()
