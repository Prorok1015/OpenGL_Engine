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

BOOST_AUTO_TEST_SUITE_END()
