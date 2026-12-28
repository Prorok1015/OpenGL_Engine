#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "edt_reimport_impact.h"
#include <map>
#include <string>
#include <vector>

// #2139: a re-import that moves a model's animated root below a new node names what the project's other files lose.

namespace {

constexpr const char* MODEL = "memory://t/model.prefab.desc";

// The model as it is, and with what its root was moved into a node below it, as the importer writes it (#2107).
constexpr const char* FLAT = R"({"__type":"prefab_desc","__version":5,"components":{"stats":{"__type":"stat_desc","hp":2}},
	"children":[{"__id":"00000000000000a1","name":"arm"}]})";
constexpr const char* WRAPPED = R"({"__type":"prefab_desc","__version":5,"children":[
	{"__id":"00000000000000c1","name":"root","components":{"stats":{"__type":"stat_desc","hp":2}},
		"children":[{"__id":"00000000000000a1","name":"arm"}]}]})";

struct impact_fixture : test_util::scene_env
{
	res::tag file(std::string_view name, std::string_view text) { return put(name, text); }

	res::tag world(std::string_view name, std::string_view children)
	{
		return put(name, std::string(R"({"__type":"world_desc","__version":5,"name":"w","systems":[],"children":[)")
			+ std::string(children) + "]}");
	}

	edt::reimport_impact::report losses(const std::vector<res::tag>& referrers, std::string_view planned = WRAPPED)
	{
		const std::vector<std::byte> bytes = test_util::to_bytes(planned);
		return edt::reimport_impact::find_losses(*assembler, *rs, { res::tag{ MODEL }, bytes, referrers, {} });
	}
};

std::string instance(std::string_view rest)
{
	return std::string(R"({"__id":"00000000000000d1","name":"N","components":{"ref":"memory://t/model.prefab.desc"})")
		+ std::string(rest) + "}";
}

}

BOOST_FIXTURE_TEST_SUITE(EdtReimportImpactTests, impact_fixture)

BOOST_AUTO_TEST_CASE(EditsOfNodesAndComponentsThatMove_AreCountedPerFile_AndOthersAreNot)
{
	file("model.prefab.desc", FLAT);
	const res::tag edited = world("edited.world.desc", instance(R"(,"overrides":[
		{"target":["00000000000000a1"],"component":"transform","path":"/position","value":[0,1,0]},
		{"target":[],"component":"stats","path":"/hp","value":7},
		{"target":[],"component":"transform","path":"/position","value":[1,0,0]}])"));
	const res::tag plain = world("plain.world.desc", instance(""));

	const edt::reimport_impact::report found = losses({ edited, plain });

	BOOST_TEST(found.complete);
	BOOST_REQUIRE_EQUAL(found.files.size(), 1u);
	BOOST_TEST(found.files[0].file == edited);
	BOOST_TEST(found.files[0].edits == 2u);
	BOOST_TEST(found.files[0].references == 0u);
	const std::string text = edt::reimport_impact::describe(found);
	BOOST_TEST(text.find("memory://t/edited.world.desc: edits 2, references 0") != std::string::npos);
	BOOST_TEST(text.find("may be incomplete") == std::string::npos);
}

BOOST_AUTO_TEST_CASE(AnEditThatReachesTheModelThroughAnotherPrefab_IsCounted)
{
	file("model.prefab.desc", FLAT);
	const res::tag holder = file("holder.prefab.desc", std::string(R"({"__type":"prefab_desc","__version":5,"children":[)")
		+ instance("") + "]}");
	const res::tag above = world("above.world.desc", R"({"__id":"00000000000000e1","name":"H",
		"components":{"ref":"memory://t/holder.prefab.desc"},"overrides":[
		{"target":["00000000000000d1","00000000000000a1"],"component":"transform","path":"/position","value":[0,1,0]}]})");

	const edt::reimport_impact::report found = losses({ holder, above });

	BOOST_REQUIRE_EQUAL(found.files.size(), 1u);
	BOOST_TEST(found.files[0].file == above);
	BOOST_TEST(found.files[0].edits == 1u);
}

BOOST_AUTO_TEST_CASE(TheTracksOfAClipAndAVariantsEntries_AreCounted)
{
	file("model.prefab.desc", FLAT);
	file("wave.anim.desc", R"({"__type":"timeline_desc","__version":1,"duration":1.0,"tracks":[
		{"target":["00000000000000a1"],"component":"transform","path":"/position","type":"vec3","times":[0.0],"values":[0,0,0]},
		{"target":[],"component":"transform","path":"/scale","type":"vec3","times":[0.0],"values":[1,1,1]}]})");
	const res::tag played = world("played.world.desc", R"({"__id":"00000000000000d1","name":"N",
		"components":{"ref":"memory://t/model.prefab.desc",
			"player":{"__type":"timeline_player_desc","clip":"memory://t/wave.anim.desc"}}})");
	const res::tag variant = file("variant.prefab.desc", R"({"__type":"prefab_desc","__version":5,"__layer":2,
		"__parent":"memory://t/model.prefab.desc","children":[{"__id":"00000000000000a1","name":"mine"}]})");

	const edt::reimport_impact::report found = losses({ played, variant });

	std::map<std::string, std::pair<std::size_t, std::size_t>> counted;
	for (const auto& entry : found.files) counted[entry.file.string()] = { entry.edits, entry.references };
	BOOST_TEST(counted[played.string()].second == 1u);
	BOOST_TEST(counted[variant.string()].first == 1u);
}

BOOST_AUTO_TEST_CASE(ANewPrefabThatDoesNotLoad_OrAFileThatDoesNot_MakesTheListIncomplete)
{
	file("model.prefab.desc", FLAT);
	BOOST_TEST(!losses({}, "not a prefab").complete);
	BOOST_TEST(!losses({ res::tag{ "memory://t/missing.world.desc" } }).complete);
}

BOOST_AUTO_TEST_CASE(TheCheckLeavesTheLoadedModelAsItWas)
{
	const res::tag model_tag = file("model.prefab.desc", FLAT);
	const auto before = load<scn::prefab_desc>(model_tag);
	losses({});
	BOOST_TEST(load<scn::prefab_desc>(model_tag)->get_root().children.front().name == "arm");
}

BOOST_AUTO_TEST_CASE(ReferrersAreFollowedThroughOtherDescFiles_AndAPartialAnswerIsSaid)
{
	const std::map<std::string, std::vector<std::string>> used{
		{ "res://model.prefab.desc", { "res://holder.prefab.desc", "project.snkproj" } },
		{ "res://holder.prefab.desc", { "res://main.level.desc", "res://holder.prefab.desc" } },
	};
	const auto find = [&](const res::tag& asset) {
		edt::usage_report report;
		report.complete = asset.string() != "res://main.level.desc";
		if (const auto found = used.find(asset.string()); found != used.end()) {
			for (const std::string& name : found->second) report.items.push_back({ name, "", edt::usage_kind::loose, false });
		}
		return report;
	};

	const edt::reimport_impact::referrers found =
		edt::reimport_impact::collect_referrers(res::tag{ "res://model.prefab.desc" }, find);

	BOOST_REQUIRE_EQUAL(found.files.size(), 2u);
	BOOST_TEST(found.files[0].string() == "res://holder.prefab.desc");
	BOOST_TEST(found.files[1].string() == "res://main.level.desc");
	BOOST_TEST(!found.complete);
}

BOOST_AUTO_TEST_SUITE_END()
