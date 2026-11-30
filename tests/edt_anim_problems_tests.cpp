#include <boost/test/unit_test.hpp>
#include "edt_anim_problems.h"
#include <snk/model_codec/res_tag.h>
#include <string>
#include <vector>

// The rows of the Problems source `anim` (#1472, #1537): a clip's rows name its file, a tween's row has none.
BOOST_AUTO_TEST_SUITE(EdtAnimProblems)

BOOST_AUTO_TEST_CASE(ATweensWarning_IsAWarningRowWithoutAFile_NamingTheField)
{
	scn::timeline_player_problem tween;
	tween.pointer = "/uniforms/albedo";
	tween.reason = "tween of 'material': alpha has no effect in the opaque queue";
	tween.warning = true;
	scn::timeline_player_problem clip;
	clip.clip = res::tag{ "res://anim/card.anim.desc" };
	clip.pointer = "/tracks/0/component";
	clip.reason = "no such component";

	const std::vector<edt::problem> rows = edt::anim_problem_publisher::to_problems({ tween, clip });

	BOOST_REQUIRE_EQUAL(rows.size(), 2u);
	BOOST_TEST((rows[0].severity == edt::problem_severity::warning));
	BOOST_TEST(rows[0].file.empty());
	BOOST_TEST(rows[0].message == "/uniforms/albedo: tween of 'material': alpha has no effect in the opaque queue");
	BOOST_TEST((rows[1].severity == edt::problem_severity::error));
	BOOST_TEST(!rows[1].file.empty());
}

BOOST_AUTO_TEST_SUITE_END()
