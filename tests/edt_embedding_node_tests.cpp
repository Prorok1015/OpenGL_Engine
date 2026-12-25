#include <boost/test/unit_test.hpp>
#include "edt_scene_document.h"
#include "edt_world_problems.h"
#include "test_scene_env.hpp"
#include <snk/scene/level/scn_world_desc.h>
#include <cstdint>
#include <vector>

// #1807: a row of Problems in a world's file leads to the node of the open level that embeds that world.
BOOST_FIXTURE_TEST_SUITE(EdtEmbeddingNodeTests, test_util::scene_env)

BOOST_AUTO_TEST_CASE(TheNodeThatEmbedsTheFileIsFound_AndAnotherFileHasNone)
{
	const res::tag file = put("hud.desc", R"({"__type":"world_desc","__version":5,"name":"hud","systems":[],"children":[]})");
	auto world = load<scn::world_desc>(put("main.desc", R"({"__type":"world_desc","__version":5,"name":"main","systems":[],"children":[
		{"__id":"00000000000000a1","name":"Room","children":[
			{"__id":"00000000000000a2","name":"Monitor","components":{"screen":{"__type":"embedded_world_desc","content":"memory://t/hud.desc"}}}]}]})"));
	BOOST_REQUIRE(world);
	edt::scene_document scene;
	scene.world_descs.push_back(*world);
	scene.world_names.emplace_back("main");
	scene.level_tag = res::tag{ "res://levels/l.desc" };

	const auto found = edt::embedding_node(scene, file);
	BOOST_REQUIRE(found.has_value());
	BOOST_TEST(found->level == "res://levels/l.desc");
	BOOST_TEST(found->world == "main");
	BOOST_TEST((found->path == std::vector<std::uint64_t>{ 0xa1, 0xa2 }));
	BOOST_TEST(!edt::embedding_node(scene, res::tag{ "memory://t/other.desc" }).has_value());
}

BOOST_AUTO_TEST_SUITE_END()
