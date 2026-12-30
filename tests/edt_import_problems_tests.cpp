#include <snk/desc/desc_node_id.h>
#include <boost/test/unit_test.hpp>
#include "edt_import_problems.h"
#include <boost/json.hpp>
#include <cstddef>
#include <string>
#include <vector>

// The Problems rows of a person's import: a texture the model names that was not loaded, and a skipped embedded texture,
// which the importer lists as "*<index>: <why>" (#1206).

BOOST_AUTO_TEST_SUITE(EdtImportProblems)

BOOST_AUTO_TEST_CASE(ASkippedEmbeddedTexture_IsNamedByItsIndexAndReason_AnotherByItsName)
{
	edt::import_intermediate imported;
	imported.missing_textures = { "*3: an embedded texture without data", "rock.png", "*x: not an index", "*12" };
	const std::vector<edt::problem> rows = edt::import_problems(imported, "m.glb");
	BOOST_REQUIRE(rows.size() == 4u);
	BOOST_TEST(rows[0].message == "'m.glb': embedded texture 3 was skipped: an embedded texture without data: its material has no sampler for it");
	BOOST_TEST(rows[1].message == "'m.glb': texture 'rock.png' was not loaded (missing or not readable): its material has no sampler for it");
	BOOST_TEST(rows[2].message.find("texture '*x: not an index' was not loaded") != std::string::npos);
	BOOST_TEST(rows[3].message.find("texture '*12' was not loaded") != std::string::npos);
	for (const edt::problem& row : rows) BOOST_TEST((row.severity == edt::problem_severity::warning));
}

// #1474: a clip kept inside the prefab does not play; its name is the model's, so it is shown escaped.
BOOST_AUTO_TEST_CASE(AClipKeptInThePrefab_IsNamed_OneWithAFileIsNot_AndTheRestAreCounted)
{
	namespace json = boost::json;
	json::array clips{ json::object{ { "name", "Run" }, { "timeline", "memory://m/m.Run.anim.desc" } } };
	clips.push_back(json::object{ { "name", "Long\nwalk" }, { "inline", json::object{} } });
	for (std::size_t i = 0; i < edt::k_import_problem_rows; ++i) clips.push_back(json::object{ { "name", "Extra" }, { "inline", json::object{} } });
	edt::import_intermediate imported;
	imported.prefab_json = json::object{ { "components", json::object{ { "animation_collection_desc", json::object{ { "clips", clips } } } } } };

	const std::vector<edt::problem> rows = edt::import_problems(imported, "m.glb");
	BOOST_REQUIRE_EQUAL(rows.size(), edt::k_import_problem_rows + 1);
	BOOST_TEST(rows.front().message.starts_with("'m.glb': the animation clip 'Long"), rows.front().message);
	BOOST_TEST(rows.front().message.find('\n') == std::string::npos);
	BOOST_TEST(rows.back().message == "'m.glb': and 1 more animation clip(s) will not play");
	BOOST_TEST((rows.front().severity == edt::problem_severity::warning));
}

// #1986: code calls a clip by its name, so a new name is told.
BOOST_AUTO_TEST_CASE(AnAnimatedRootThatKeepsItsPose_IsNamed)
{
	const std::string id = desc::format_node_id(desc::derive_node_id("Rig/#animated"));
	edt::import_intermediate imported;
	imported.prefab_json = boost::json::parse(R"({"children":[{"__id":")" + id + R"(","name":"Rig","transform":{"scale":[1,2,1]}}]})").as_object();
	const std::vector<edt::problem> rows = edt::import_problems(imported, "m.glb");
	BOOST_REQUIRE(rows.size() == 1u);
	BOOST_TEST(rows[0].message.find("the animated root 'Rig'") != std::string::npos);
	imported.prefab_json["transform"] = boost::json::object{};
	BOOST_TEST(edt::import_problems(imported, "m.glb").empty());
}

BOOST_AUTO_TEST_CASE(AMapThatDoesNotShow_SaysWhy_AndTheRestAreCounted)
{
	using fault = edt::import_intermediate::map_fault;
	edt::import_intermediate imported;
	imported.map_warnings = { { "Wo\nod", "occlusion", fault::other_uv_set }, { "Steel", "normal", fault::no_tangents } };
	const std::vector<edt::problem> two = edt::import_problems(imported, "m.glb");
	BOOST_REQUIRE_EQUAL(two.size(), 2u);
	BOOST_TEST(two[0].message.starts_with("'m.glb': the occlusion map of the material 'Wo"), two[0].message);
	BOOST_TEST(two[0].message.find("another uv set") != std::string::npos, two[0].message);
	BOOST_TEST(two[0].message.find('\n') == std::string::npos);
	BOOST_TEST(two[1].message.starts_with("'m.glb': the normal map of the material 'Steel' is off"), two[1].message);

	imported.map_warnings = { { "Atlas", "base color", fault::transformed }, { "Lamp", "glow", fault::no_glow } };
	const std::vector<edt::problem> silent_before = edt::import_problems(imported, "m.glb");
	BOOST_REQUIRE_EQUAL(silent_before.size(), 2u);
	BOOST_TEST(silent_before[0].message.find("KHR_texture_transform") != std::string::npos, silent_before[0].message);
	BOOST_TEST(silent_before[1].message.starts_with("'m.glb': the glow of the material 'Lamp' is off"), silent_before[1].message);

	imported.map_warnings.assign(edt::k_import_problem_rows + 1, { "Steel", "normal", fault::no_tangents });
	imported.map_warnings_not_listed = 4;
	const std::vector<edt::problem> many = edt::import_problems(imported, "m.glb");
	BOOST_REQUIRE_EQUAL(many.size(), edt::k_import_problem_rows + 1);
	BOOST_TEST(many.back().message == "'m.glb': and 5 more map(s) do not show");
}

// #2209
BOOST_AUTO_TEST_CASE(MaterialsTakenForNoMetals_AreOneNote)
{
	edt::import_intermediate imported;
	imported.unstated_metals = { "Bo\ndy", "Head" };
	const std::vector<edt::problem> two = edt::import_problems(imported, "m.glb");
	BOOST_REQUIRE_EQUAL(two.size(), 1u);
	BOOST_TEST((two[0].severity == edt::problem_severity::note));
	BOOST_TEST(two[0].message.find('\n') == std::string::npos);
	BOOST_TEST(two[0].message.find("dy', 'Head'. If one is, set its Metallic to 1") != std::string::npos, two[0].message);

	imported.unstated_metals_not_listed = 4;
	const std::vector<edt::problem> many = edt::import_problems(imported, "m.glb");
	BOOST_REQUIRE_EQUAL(many.size(), 1u);
	BOOST_TEST(many[0].message.find("'Head' and 4 more.") != std::string::npos, many[0].message);
}

BOOST_AUTO_TEST_CASE(ARenamedClip_IsNamedWithBothNames_AndTheRestAreCounted)
{
	edt::import_intermediate imported;
	imported.renamed_clips = { { "Mo\nve", "Mo\nve_2" }, { "", "clip_2" } };
	const std::vector<edt::problem> two = edt::import_problems(imported, "m.glb");
	BOOST_REQUIRE_EQUAL(two.size(), 2u);
	BOOST_TEST(two[0].message.starts_with("'m.glb': several animation clips are named 'Mo"), two[0].message);
	BOOST_TEST(two[0].message.ends_with("ve_2'"), two[0].message);
	BOOST_TEST(two[0].message.find('\n') == std::string::npos);
	BOOST_TEST(two[1].message == "'m.glb': several animation clips have no name: one of them is now 'clip_2'");
	for (const edt::problem& row : two) BOOST_TEST((row.severity == edt::problem_severity::warning));

	imported.renamed_clips.assign(edt::k_import_problem_rows + 1, { "Move", "Move_2" });
	imported.renamed_clips_not_listed = 4;
	const std::vector<edt::problem> many = edt::import_problems(imported, "m.glb");
	BOOST_REQUIRE_EQUAL(many.size(), edt::k_import_problem_rows + 1);
	BOOST_TEST(many.back().message == "'m.glb': and 5 more animation clip(s) were renamed");
}

BOOST_AUTO_TEST_SUITE_END()
