#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "edt_instance_material.h"
#include "edt_override_edit.h"
#include "edt_scene_document.h"
#include <snk/editor/edt_editor_services.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/level/scn_world_desc.h>
#include <boost/json/parse.hpp>
#include <cstdint>
#include <format>
#include <span>
#include <string>

// #1403 (EPIC-82 c, PR 3b): the material an instance gives a node, as the value of an embedded data document and the sink that writes it
// back as the one `set /material` record of the instance node.

namespace {

using prefab_node = scn::prefab_desc::prefab_node;
namespace json = boost::json;

constexpr std::uint64_t INST_ID = 0xc5;
constexpr std::uint64_t MESH_ID = 0xe1;

constexpr const char* WORLD = R"({
	"__type": "world_desc", "__version": 5, "name": "w0", "systems": [],
	"children": [ { "__id": "00000000000000c2", "name": "Box" } ]
})";

constexpr const char* MODEL = R"({ "__type": "prefab_desc", "__version": 5, "name": "model", "children": [
	{ "__id": "00000000000000e1", "name": "mesh", "components": {
		"mesh": { "__type": "mesh_node_desc", "vx_end": 3, "ind_end": 3, "material": "memory://t/a.mat.desc" } } } ] })";

struct instance_fixture : test_util::scene_env
{
	instance_fixture()
	{
		services.base_descs = descs.get();
		services.base_resources = rs.get();
		services.base_assembler = assembler.get();
		put("a.mat.desc", R"({ "__type": "material_desc" })");
		put("model.prefab.desc", MODEL);
		auto loaded = load<scn::world_desc>(put("w0.desc", WORLD));
		BOOST_REQUIRE(loaded);
		scene.world_descs.push_back(*loaded);
		scene.world_names.emplace_back("w0");
		scene.active_world_idx = 0;
		scene.set_pusher([] { return true; });
		scene.set_world_reloader([](std::size_t) { return true; });

		prefab_node instance;
		instance.name = "Inst";
		instance.node_id = INST_ID;
		instance.components["inst"].type_name = "prefab_desc";
		instance.components["inst"].parent_desc = require_loaded<desc::desc_base>(tag_of("model.prefab.desc"));
		scene.world_descs[0].get_root().children.push_back(instance);
		scene.commit("Add instance");
	}

	edt::instance_material_site site() const { return { { INST_ID }, { MESH_ID }, "mesh" }; }

	prefab_node& instance() { return scene.world_descs[0].get_root().children.back(); }

	json::object canonical(std::string_view queue) const
	{
		return json::parse(std::format(R"({{ "__type": "material_desc", "__version": {}, "__parent": "memory://t/a.mat.desc", "queue": "{}" }})",
			descs->current_version("material_desc"), queue)).as_object();
	}

	std::size_t records() { return instance().overrides.size(); }

	edt::editor_services services;
	edt::scene_document scene;
};

}

BOOST_FIXTURE_TEST_SUITE(EdtInstanceMaterial, instance_fixture)

BOOST_AUTO_TEST_CASE(TheAnchor_NamesTheInstanceTheMeshNodeAndTheField)
{
	BOOST_TEST(edt::instance_material_anchor(site()) == "node:c5/e1/mesh/material");
	BOOST_TEST(edt::instance_material_anchor({ { 0xc5, 0xab }, {}, "mesh" }) == "node:c5.ab/mesh/material");
}

BOOST_AUTO_TEST_CASE(AnInstanceWithoutARecord_OpensAValueOverThePrefabsMaterial)
{
	const edt::instance_material_value opened = edt::instance_material_of(scene, services, site());

	BOOST_REQUIRE_MESSAGE(opened.error.empty(), opened.error);
	BOOST_TEST(opened.value.value.at("__type").as_string() == "material_desc");
	BOOST_TEST(opened.value.value.at("__parent").as_string() == "memory://t/a.mat.desc");
	BOOST_TEST(opened.value.label == "Material of Inst");
	BOOST_TEST(records() == 0u);
}

BOOST_AUTO_TEST_CASE(ARecord_IsTheValueTheWindowOpens)
{
	edt::override_edit::set_whole_value(instance(), std::span<const std::uint64_t>(&MESH_ID, 1), "mesh", "/material", json::value(canonical("transparent")),
		descs->current_version("mesh_node_desc"));
	const edt::instance_material_value opened = edt::instance_material_of(scene, services, site());

	BOOST_REQUIRE_MESSAGE(opened.error.empty(), opened.error);
	BOOST_TEST(opened.value.value.at("queue").as_string() == "transparent");
}

BOOST_AUTO_TEST_CASE(ANodeThatIsNoInstance_AndAMissingNode_AreRefusedWithAReason)
{
	edt::instance_material_site plain = site();
	plain.instance = { 0xc2 };
	BOOST_TEST(!edt::instance_material_of(scene, services, plain).error.empty());
	plain.instance = { 0x99 };
	BOOST_TEST(!edt::instance_material_of(scene, services, plain).error.empty());
	edt::instance_material_site wrong = site();
	wrong.component = "nothing";
	BOOST_TEST(!edt::instance_material_of(scene, services, wrong).error.empty());
}

BOOST_AUTO_TEST_CASE(TheSink_WritesOneRecordAndOneStepOfTheHistory_ASecondSaveReplacesIt)
{
	edt::instance_material_value opened = edt::instance_material_of(scene, services, site());
	BOOST_REQUIRE(opened.error.empty());
	scene.mark_clean();
	const std::uint64_t generation = scene.generation();

	const edt::save_result first = opened.value.sink(opened.value.value, canonical("transparent"));
	BOOST_REQUIRE_MESSAGE(first.saved, first.error);
	BOOST_TEST(scene.generation() == generation + 1);
	BOOST_TEST(scene.is_dirty());
	BOOST_REQUIRE(records() == 1u);
	BOOST_TEST(instance().overrides[0].path == "/material");
	BOOST_TEST(instance().overrides[0].component == "mesh");
	BOOST_TEST(instance().overrides[0].value.as_object().at("queue").as_string() == "transparent");

	const edt::save_result second = opened.value.sink(canonical("transparent"), canonical("mix"));
	BOOST_REQUIRE_MESSAGE(second.saved, second.error);
	BOOST_REQUIRE(records() == 1u);
	BOOST_TEST(instance().overrides[0].value.as_object().at("queue").as_string() == "mix");
}

BOOST_AUTO_TEST_CASE(TheSink_Undo_TakesTheRecordBack)
{
	edt::instance_material_value opened = edt::instance_material_of(scene, services, site());
	BOOST_REQUIRE(opened.error.empty());
	BOOST_REQUIRE(opened.value.sink(opened.value.value, canonical("transparent")).saved);
	BOOST_REQUIRE(records() == 1u);

	BOOST_REQUIRE(scene.undo());
	BOOST_TEST(records() == 0u);
}

BOOST_AUTO_TEST_CASE(TheSink_RefusesARecordThatChangedElsewhere_AndWritesNothing)
{
	edt::instance_material_value opened = edt::instance_material_of(scene, services, site());
	BOOST_REQUIRE(opened.error.empty());
	edt::override_edit::set_whole_value(instance(), std::span<const std::uint64_t>(&MESH_ID, 1), "mesh", "/material", json::value(canonical("mix")),
		descs->current_version("mesh_node_desc"));
	const std::uint64_t generation = scene.generation();

	const edt::save_result refused = opened.value.sink(opened.value.value, canonical("transparent"));

	BOOST_TEST(!refused.saved);
	BOOST_TEST(!refused.error.empty());
	BOOST_TEST(scene.generation() == generation);
	BOOST_REQUIRE(records() == 1u);
	BOOST_TEST(instance().overrides[0].value.as_object().at("queue").as_string() == "mix");
}

BOOST_AUTO_TEST_CASE(TheSink_RefusesWhenPlayRuns_AndWhenTheNodeIsGone)
{
	edt::instance_material_value opened = edt::instance_material_of(scene, services, site());
	BOOST_REQUIRE(opened.error.empty());

	scene.set_edits_locked(true);
	BOOST_TEST(!opened.value.sink(opened.value.value, canonical("transparent")).saved);
	scene.set_edits_locked(false);
	BOOST_TEST(records() == 0u);

	scene.world_descs[0].get_root().children.pop_back();
	BOOST_TEST(!opened.value.sink(opened.value.value, canonical("transparent")).saved);
}

BOOST_AUTO_TEST_SUITE_END()
