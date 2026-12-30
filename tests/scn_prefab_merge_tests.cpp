#include <boost/test/unit_test.hpp>
#include "test_endless_prefabs.hpp"
#include "test_scene_env.hpp"
#include <snk/model_codec/scn_glm_json_convert.h>
#include <snk/desc/desc_node_id.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/model_codec/res_asset_id.h>
#include <snk/resource/res_asset_index.h>
#include <snk/resource/res_diagnostics.h>
#include <snk/resource/res_reference_cycle.h>
#include <snk/common/logger/engine_log_sinks.h>
#include <snk/common/ds/ds_store.hpp>
#include <snk/project/prj_project.h>
#include <snk/scene/scn_scene_service_init.h>
#include <glm/gtc/matrix_transform.hpp>
#include <algorithm>
#include <boost/json/monotonic_resource.hpp>
#include <cstddef>
#include <format>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Behavior of prefab assembly: parse/serialize, hierarchy spawning, override merge for explicit
// nested instances, and hot reload. Descs live in a RAM resolver; no GPU, window or disk.

// Non-namespaced entry point that assembles a prefab_node as an *override* node (nested instance).
void assemble_prefab_node(scn::ecs_assembler& assembler, entt::registry& reg, entt::entity e, const scn::prefab_desc::prefab_node& node);

namespace json = boost::json;

namespace {

constexpr const char* BASE_PREFAB = R"({
	"__type": "prefab_desc", "__version": 2,
	"transform": { "position": [1, 2, 3] },
	"components": { "stat": { "__type": "stat_desc", "hp": 10, "label": "base", "limits": { "min": 1, "max": 10 } } },
	"children": [
		{ "__id": "00000000000000a1", "name": "arm",
		  "transform": { "position": [5, 0, 0], "rotation": [0, 90, 0], "scale": [2, 2, 2] },
		  "components": { "stat": { "__type": "stat_desc", "hp": 3 } } },
		{ "__id": "00000000000000a2", "name": "leg", "components": { "stat": { "__type": "stat_desc", "hp": 4 } } },
		{ "__id": "00000000000000a3", "name": "Light", "components": { "Light": { "__type": "directional_light_desc" } } }
	]
})";

// An explicit nested instance of base.prefab.desc with local overrides. Its records address the base's nodes
// by id (a1 is the base's arm); add_node brings a node of its own.
constexpr const char* INSTANCE_PREFAB = R"({
	"__type": "prefab_desc", "__version": 3,
	"components": {
		"prefab_desc": { "__type": "prefab_desc", "__parent": "memory://t/base.prefab.desc" }
	},
	"overrides": [
		{ "target": [], "component": "stat", "path": "/hp", "value": 99 },
		{ "target": ["00000000000000a1"], "component": "transform", "path": "/position", "value": [7, 0, 0] },
		{ "target": ["00000000000000a1"], "component": "stat", "path": "/hp", "value": 30 },
		{ "target": [], "op": "add_node", "value": { "__id": "00000000000000e1", "name": "extra",
			"components": { "stat": { "__type": "stat_desc", "hp": 1 } } } }
	]
})";

// An instance of the base with the given records (the text between the brackets of "overrides").
std::string instance_with(std::string_view records)
{
	return std::string(R"({"__type":"prefab_desc","__version":3,
		"components":{"prefab_desc":{"__type":"prefab_desc","__parent":"memory://t/base.prefab.desc"}},
		"overrides":[)") + std::string(records) + "]}";
}

// A record on the base's arm (a1); `body` is the rest of the record after the target.
std::string on_arm(std::string_view body)
{
	return std::string(R"({"target":["00000000000000a1"],)") + std::string(body) + "}";
}

std::string on_leg(std::string_view body)
{
	return std::string(R"({"target":["00000000000000a2"],)") + std::string(body) + "}";
}

glm::vec3 translation_of(entt::registry& reg, entt::entity e)
{
	return glm::vec3(reg.get<scn::local_transform>(e).local[3]);
}

float scale_x_of(entt::registry& reg, entt::entity e)
{
	return glm::length(glm::vec3(reg.get<scn::local_transform>(e).local[0]));
}

entt::entity child_named(entt::registry& reg, entt::entity parent, std::string_view name)
{
	if (auto* children = reg.try_get<scn::children_component>(parent)) {
		for (auto c : children->children) {
			if (auto* n = reg.try_get<scn::name_component>(c); n && n->name == name) return c;
		}
	}
	return entt::null;
}

std::vector<std::string> child_names(entt::registry& reg, entt::entity parent)
{
	std::vector<std::string> out;
	if (auto* children = reg.try_get<scn::children_component>(parent)) {
		for (auto c : children->children) out.push_back(reg.get<scn::name_component>(c).name);
	}
	return out;
}

struct prefab_fixture : test_util::scene_env
{
	// Parses `text` into a standalone prefab_desc (no resource involved).
	scn::prefab_desc parse(const char* text)
	{
		scn::prefab_desc d;
		d.deserialize(*descs, parse_migrated(text));
		pump();
		return d;
	}
};

}

BOOST_FIXTURE_TEST_SUITE(ScnPrefabMergeTests, prefab_fixture)

// ---------------------------------------------------------------- parse / serialize

BOOST_AUTO_TEST_CASE(Parse_ReadsRootTransformComponentsAndChildrenInOrder)
{
	auto d = parse(BASE_PREFAB);
	const auto& root = d.get_root();
	BOOST_TEST((root.position == glm::vec3{ 1, 2, 3 }));
	BOOST_TEST((root.scale == glm::vec3{ 1 }));
	BOOST_REQUIRE(root.components.contains("stat"));
	BOOST_TEST(root.components.at("stat").type_name == "stat_desc");
	BOOST_TEST(root.components.at("stat").overrides.at("hp").as_int64() == 10);

	BOOST_REQUIRE(root.children.size() == 3u);
	BOOST_TEST(root.children[0].name == "arm");
	BOOST_TEST(root.children[1].name == "leg");
	BOOST_TEST(root.children[2].name == "Light");
	BOOST_TEST((root.children[0].rotation == glm::vec3{ 0, 90, 0 }));
	BOOST_TEST((root.children[0].scale == glm::vec3{ 2 }));
}

BOOST_AUTO_TEST_CASE(Parse_V1TypedChildBecomesANodeWithOneComponentNamedAfterIt)
{
	auto d = parse(R"({"children":{"Light":{"__type":"directional_light_desc"}}})");
	const auto& light = d.get_root().children[0];
	BOOST_REQUIRE(light.components.size() == 1u);
	BOOST_REQUIRE(light.components.contains("Light"));
	BOOST_TEST(light.components.at("Light").type_name == "directional_light_desc");
}

BOOST_AUTO_TEST_CASE(Parse_StringComponentBecomesParentReference)
{
	put("mat.desc", R"({"__type":"stat_desc","hp":5})");
	auto d = parse(R"({"components":{"comp":"memory://t/mat.desc"}})");
	const auto& c = d.get_root().components.at("comp");
	BOOST_TEST(c.type_name.empty());
	BOOST_REQUIRE(c.parent_desc.is_valid());
	BOOST_TEST(c.parent_desc.get_tag() == tag_of("mat.desc"));
	BOOST_TEST(c.overrides.empty());
}

BOOST_AUTO_TEST_CASE(Parse_ParentKeepsOverridesButStripsReservedKeys)
{
	put("p.desc", R"({"__type":"stat_desc","hp":5})");
	auto d = parse(R"({"components":{"c":{"__type":"stat_desc","__parent":"memory://t/p.desc","hp":8}}})");
	const auto& c = d.get_root().components.at("c");
	BOOST_TEST(c.type_name == "stat_desc");
	BOOST_TEST(c.parent_desc.is_valid());
	BOOST_TEST(!c.overrides.contains("__type"));
	BOOST_TEST(!c.overrides.contains("__parent"));
	BOOST_TEST(c.overrides.at("hp").as_int64() == 8);
}

BOOST_AUTO_TEST_CASE(Serialize_OmitsDefaultsAndWritesEveryNodeAsAnObjectInAnArray)
{
	auto d = parse(BASE_PREFAB);
	json::object out;
	d.serialize(out);

	BOOST_TEST((json::value_to<glm::vec3>(out.at("transform").at("position")) == glm::vec3{ 1, 2, 3 }));
	BOOST_TEST(!out.at("transform").as_object().contains("scale")); // default scale not written
	BOOST_TEST(out.at("components").at("stat").at("hp").to_number<int>() == 10);

	const auto& children = out.at("children").as_array();
	std::vector<std::string> names;
	for (auto& child : children) names.emplace_back(child.at("name").as_string());
	BOOST_TEST((names == std::vector<std::string>{ "arm", "leg", "Light" }));

	// the typed light stays a component of its node: there is no one-line form
	const auto& light = children[2].as_object();
	BOOST_TEST(light.at("__id").as_string() == "00000000000000a3");
	BOOST_TEST(light.at("components").at("Light").at("__type").as_string() == "directional_light_desc");
	// default transform is not written
	BOOST_TEST(children[1].as_object().contains("components"));
	BOOST_TEST(!children[1].as_object().contains("transform"));
}

BOOST_AUTO_TEST_CASE(Serialize_ThenParse_IsStable)
{
	auto d = parse(BASE_PREFAB);
	json::object first;
	d.serialize(first);

	scn::prefab_desc again;
	again.deserialize(*descs, first);
	pump();
	json::object second;
	again.serialize(second);

	BOOST_TEST((json::value(first) == json::value(second)));
}

BOOST_AUTO_TEST_CASE(Serialize_ParentOnlyComponentIsWrittenAsTagString)
{
	put("arm.desc", R"({"__type":"stat_desc","hp":5})");
	auto d = parse(R"({"children":{"arm":"memory://t/arm.desc"}})");
	const auto id = d.get_root().children[0].node_id;
	json::object out;
	d.serialize(out);

	const auto& arm = out.at("children").as_array().at(0).as_object();
	BOOST_TEST(arm.at("__id").as_string() == desc::format_node_id(id));
	BOOST_TEST(arm.at("name").as_string() == "arm");
	BOOST_TEST(arm.at("components").at("arm").is_string());
	BOOST_TEST(arm.at("components").at("arm").as_string() == "memory://t/arm.desc");

	scn::prefab_desc again;
	again.deserialize(*descs, out);
	pump();
	BOOST_TEST(again.get_root().children[0].node_id == id);
	BOOST_TEST(again.get_root().children[0].components.at("arm").parent_desc.get_tag() == tag_of("arm.desc"));
}

BOOST_AUTO_TEST_CASE(PrefabNode_LocalTransformComposesTranslateRotateScale)
{
	scn::prefab_desc::prefab_node n;
	n.position = { 1, 2, 3 };
	n.scale = { 2, 2, 2 };
	auto m = n.get_local_transform();
	BOOST_TEST((glm::vec3(m[3]) == glm::vec3{ 1, 2, 3 }));
	BOOST_TEST(glm::length(glm::vec3(m[0])) == 2.0f, boost::test_tools::tolerance(1e-5f));

	n.rotation = { 0, 90, 0 }; // yaw 90 degrees: local X axis ends up along -Z
	auto r = n.get_local_transform();
	BOOST_TEST(r[0][2] == -2.0f, boost::test_tools::tolerance(1e-4f));
}

// ---------------------------------------------------------------- assemble_prefab

BOOST_AUTO_TEST_CASE(AssemblePrefab_SpawnsRootComponentsChildrenAndHierarchy)
{
	auto tag = put("base.prefab.desc", BASE_PREFAB);
	auto prefab = load<scn::prefab_desc>(tag);
	BOOST_REQUIRE(prefab);

	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *prefab, "my_root", tag);

	// root
	BOOST_TEST((translation_of(reg, root) == glm::vec3{ 1, 2, 3 }));
	BOOST_TEST(reg.get<scn::name_component>(root).name == "my_root");
	BOOST_TEST(reg.all_of<scn::world_transform>(root));
	BOOST_TEST(reg.all_of<scn::depth_level>(root));
	BOOST_TEST(reg.get<scn::prefab_instance>(root).source_prefab == tag);
	const auto& stat = reg.get<test_util::stat_component>(root);
	BOOST_TEST(stat.hp == 10);
	BOOST_TEST(stat.label == "base");
	BOOST_TEST(stat.limit_min == 1);
	BOOST_TEST(stat.limit_max == 10);

	// children, in declaration order, parented to the root
	BOOST_TEST((child_names(reg, root) == std::vector<std::string>{ "arm", "leg", "Light" }));
	auto arm = child_named(reg, root, "arm");
	auto leg = child_named(reg, root, "leg");
	auto light = child_named(reg, root, "Light");
	for (auto c : { arm, leg, light }) {
		BOOST_REQUIRE(reg.valid(c));
		BOOST_TEST((reg.get<scn::parent_component>(c).parent == root));
		BOOST_TEST(reg.all_of<scn::local_transform>(c));
		BOOST_TEST(reg.all_of<scn::world_transform>(c));
	}
	BOOST_TEST((translation_of(reg, arm) == glm::vec3{ 5, 0, 0 }));
	BOOST_TEST(scale_x_of(reg, arm) == 2.0f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(reg.get<test_util::stat_component>(arm).hp == 3);
	BOOST_TEST(reg.get<test_util::stat_component>(leg).hp == 4);
	BOOST_TEST(reg.all_of<scn::directional_light>(light)); // shorthand child spawned its typed component
	BOOST_TEST(!reg.all_of<test_util::stat_component>(light));
}

// #2241: the meshes of a model find its skeleton by its weights, whatever prefab file the instance names.
namespace {

std::string skinned_mesh(std::string_view id, std::string_view name)
{
	return std::format(R"({{"__id":"{}","name":"{}","components":{{"skinning_desc":{{"__type":"skinning_desc",
		"bone_count":1,"skinning_tag":"memory://t/hero.prefab.desc"}}}}}})", id, name);
}

constexpr const char* HERO_WEIGHTS =
	R"("skin_weights_desc":{"__type":"skin_weights_desc","tag":"memory://t/hero.prefab.desc","weights":[[0]]})";

std::string reference(std::string_view id, std::string_view name, std::string_view prefab, std::string_view children = "")
{
	return std::format(R"({{"__id":"{}","name":"{}","components":{{"prefab_desc":{{"__type":"prefab_desc",
		"__parent":"memory://t/{}"}}}},"children":[{}]}})", id, name, prefab, children);
}

entt::entity child_of(const entt::registry& reg, entt::entity parent, std::string_view name)
{
	for (const entt::entity child : reg.get<scn::children_component>(parent).children) {
		if (reg.get<scn::name_component>(child).name == name) return child;
	}
	BOOST_FAIL("no child " << name);
	return entt::null;
}

entt::entity skeleton_of(const entt::registry& reg, entt::entity model, std::string_view mesh)
{
	entt::entity at = child_of(reg, model, mesh);
	return reg.get<scn::skinning_component>(at).skeleton_entity;
}

}

BOOST_AUTO_TEST_CASE(AVariantOfASkinnedModel_KeepsASkeletonOfItsOwn_WithAMeshThatIsAPrefab)
{
	put("cloak.prefab.desc", std::format(R"({{"__type":"prefab_desc","__version":3,"components":{{"skinning_desc":{{
		"__type":"skinning_desc","bone_count":1,"skinning_tag":"memory://t/hero.prefab.desc"}}}}}})"));
	const std::string hero_file = std::format(R"({{"__type":"prefab_desc","__version":3,"components":{{{}}},"children":[{},{}]}})",
		HERO_WEIGHTS, skinned_mesh("00000000000000b1", "body"), reference("00000000000000b2", "cloak", "cloak.prefab.desc"));
	put("hero.prefab.desc", hero_file);
	put("elite.prefab.desc", std::format(R"({{"__type":"prefab_desc","__version":3,"components":{{"prefab_desc":{{
		"__type":"prefab_desc","__parent":"memory://t/hero.prefab.desc"}}}}}})"));
	const auto tag = put("group.prefab.desc", std::format(R"({{"__type":"prefab_desc","__version":3,"children":[{},{}]}})",
		reference("00000000000000c1", "first", "elite.prefab.desc"),
		reference("00000000000000c2", "hero", "hero.prefab.desc", reference("00000000000000c3", "rider", "elite.prefab.desc"))));
	auto prefab = load<scn::prefab_desc>(tag);
	BOOST_REQUIRE(prefab);

	entt::registry reg;
	const entt::entity group = reg.create();
	scn::assemble_prefab(*assembler, reg, group, *prefab, "group", tag);

	const entt::entity first = child_of(reg, group, "first");
	const entt::entity hero = child_of(reg, group, "hero");
	const entt::entity rider = child_of(reg, hero, "rider");
	for (const entt::entity model : { first, hero, rider }) {
		BOOST_TEST((skeleton_of(reg, model, "body") == model));
		BOOST_TEST((skeleton_of(reg, model, "cloak") == model));
	}

	// The Prefab Editor opens a file under a working tag of its own, which the instance then names.
	const auto working = put("working.prefab.desc", hero_file);
	auto edited = load<scn::prefab_desc>(working);
	BOOST_REQUIRE(edited);
	entt::registry editor;
	const entt::entity opened = editor.create();
	scn::assemble_prefab(*assembler, editor, opened, *edited, "hero", working);
	BOOST_TEST((skeleton_of(editor, opened, "body") == opened));
	BOOST_TEST((skeleton_of(editor, opened, "cloak") == opened));
}

// Nodes that are no instance of anything, as a model unpacked into its level.
BOOST_AUTO_TEST_CASE(TwoUnpackedSkinnedModelsUnderOneNode_HaveASkeletonEach)
{
	const auto model = [](std::string_view id, std::string_view name, std::string_view mesh_id) {
		return std::format(R"({{"__id":"{}","name":"{}","components":{{{}}},"children":[{}]}})",
			id, name, HERO_WEIGHTS, skinned_mesh(mesh_id, "body"));
	};
	const auto tag = put("group.prefab.desc", std::format(R"({{"__type":"prefab_desc","__version":3,"children":[{},{}]}})",
		model("00000000000000c1", "first", "00000000000000b1"), model("00000000000000c2", "second", "00000000000000b2")));
	auto prefab = load<scn::prefab_desc>(tag);
	BOOST_REQUIRE(prefab);

	entt::registry reg;
	const entt::entity group = reg.create();
	scn::assemble_prefab(*assembler, reg, group, *prefab, "group", tag);

	for (const std::string_view name : { "first", "second" }) {
		const entt::entity placed = child_of(reg, group, name);
		BOOST_TEST((skeleton_of(reg, placed, "body") == placed));
	}
}

BOOST_AUTO_TEST_CASE(AssemblePrefab_EmitsTransformAndHierarchyEvents)
{
	auto tag = put("base.prefab.desc", BASE_PREFAB);
	auto prefab = load<scn::prefab_desc>(tag);
	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *prefab, "r", tag);

	auto& transforms = reg.ctx().get<ecs::event<scn::transform_updated>>();
	auto& hierarchy = reg.ctx().get<ecs::event<scn::hierarchy_updated>>();
	// root + three children
	BOOST_TEST(transforms.size() == 4u);
	BOOST_TEST(hierarchy.size() == 4u);
	BOOST_TEST((transforms.list().front() == root));
}

BOOST_AUTO_TEST_CASE(AssemblePrefab_WithoutSourceTagDoesNotMarkInstance)
{
	auto prefab = parse(BASE_PREFAB);
	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, prefab, "", res::tag{});
	BOOST_TEST(!reg.all_of<scn::prefab_instance>(root));
	BOOST_TEST(!reg.all_of<scn::name_component>(root)); // empty name is not recorded
}

BOOST_AUTO_TEST_CASE(AssemblePrefab_ParentDescComponentIsTrackedWithItsLocalOverrides)
{
	put("stat_a.desc", R"({"__type":"stat_desc","hp":1,"label":"A"})");
	auto prefab = parse(R"({"components":{"stat":{"__type":"stat_desc","__parent":"memory://t/stat_a.desc","hp":50}}})");
	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, prefab, "r", res::tag{});

	const auto& s = reg.get<test_util::stat_component>(root);
	BOOST_TEST(s.hp == 50);        // local override
	BOOST_TEST(s.label == "A");    // inherited from the parent desc

	const auto& tracked = reg.get<scn::component_tracker>(root).tracked_components.at("stat");
	BOOST_TEST(tracked.source_desc == tag_of("stat_a.desc"));
	BOOST_TEST(tracked.local_overrides.at("hp").as_int64() == 50);
}

// ---------------------------------------------------------------- nested instance + override merge

BOOST_AUTO_TEST_CASE(NestedInstance_MergesComponentsChildrenAndRecordsOverrides)
{
	auto base_tag = put("base.prefab.desc", BASE_PREFAB);
	auto inst_tag = put("inst.prefab.desc", INSTANCE_PREFAB);
	auto inst = load<scn::prefab_desc>(inst_tag);
	BOOST_REQUIRE(inst);

	entt::registry reg;
	auto e = reg.create();
	assemble_prefab_node(*assembler, reg, e, inst->get_root());

	// instance bookkeeping
	const auto& pi = reg.get<scn::prefab_instance>(e);
	BOOST_TEST(pi.source_prefab == base_tag);
	BOOST_TEST(pi.local_overrides.overrides.size() == 4u);

	// root component: override value wins, untouched base values survive (top-level keys merge)
	const auto& stat = reg.get<test_util::stat_component>(e);
	BOOST_TEST(stat.hp == 99);
	BOOST_TEST(stat.label == "base");
	BOOST_TEST(stat.limit_max == 10);

	// base children first (in order), override-only children after
	BOOST_TEST((child_names(reg, e) == std::vector<std::string>{ "arm", "leg", "Light", "extra" }));

	auto arm = child_named(reg, e, "arm");
	BOOST_TEST((translation_of(reg, arm) == glm::vec3{ 7, 0, 0 })); // overridden
	BOOST_TEST(scale_x_of(reg, arm) == 2.0f, boost::test_tools::tolerance(1e-5f)); // inherited from base
	BOOST_TEST(reg.get<test_util::stat_component>(arm).hp == 30);

	BOOST_TEST(reg.get<test_util::stat_component>(child_named(reg, e, "leg")).hp == 4); // base only
	auto extra = child_named(reg, e, "extra");
	BOOST_REQUIRE(reg.valid(extra));
	BOOST_TEST(reg.get<test_util::stat_component>(extra).hp == 1);        // override only
	BOOST_TEST((translation_of(reg, extra) == glm::vec3{ 0 }));
}

BOOST_AUTO_TEST_CASE(NestedInstance_ChildRotationInheritedWhenOnlyPositionOverridden)
{
	put("base.prefab.desc", BASE_PREFAB);
	auto inst = parse(INSTANCE_PREFAB);
	entt::registry reg;
	auto e = reg.create();
	assemble_prefab_node(*assembler, reg, e, inst.get_root());

	auto arm = child_named(reg, e, "arm");
	scn::prefab_desc::prefab_node expected;
	expected.position = { 7, 0, 0 };
	expected.rotation = { 0, 90, 0 };
	expected.scale = { 2, 2, 2 };
	const auto m = reg.get<scn::local_transform>(arm).local;
	const auto want = expected.get_local_transform();
	for (int c = 0; c < 4; ++c)
		for (int r = 0; r < 4; ++r)
			BOOST_TEST(m[c][r] == want[c][r], boost::test_tools::tolerance(1e-4f));
}

// A record is an override even when it equals the default: the base's arm sits at 5 / yaw 90 / scale 2.
BOOST_AUTO_TEST_CASE(NestedInstance_OverridingPositionBackToZeroIsHonored)
{
	put("base.prefab.desc", BASE_PREFAB);
	auto inst = parse(instance_with(on_arm(R"("component":"transform","path":"/position","value":[0,0,0])")).c_str());
	entt::registry reg;
	auto e = reg.create();
	assemble_prefab_node(*assembler, reg, e, inst.get_root());
	BOOST_TEST((translation_of(reg, child_named(reg, e, "arm")) == glm::vec3{ 0 }));
}

BOOST_AUTO_TEST_CASE(NestedInstance_OverridingScaleBackToOneIsHonored)
{
	put("base.prefab.desc", BASE_PREFAB);
	auto inst = parse(instance_with(on_arm(R"("component":"transform","path":"/scale","value":[1,1,1])")).c_str());
	entt::registry reg;
	auto e = reg.create();
	assemble_prefab_node(*assembler, reg, e, inst.get_root());
	BOOST_TEST(scale_x_of(reg, child_named(reg, e, "arm")) == 1.0f, boost::test_tools::tolerance(1e-5f));
}

BOOST_AUTO_TEST_CASE(NestedInstance_OverridingRotationBackToZeroIsHonored)
{
	put("base.prefab.desc", BASE_PREFAB);
	auto inst = parse(instance_with(on_arm(R"("component":"transform","path":"/rotation","value":[0,0,0])")).c_str());
	entt::registry reg;
	auto e = reg.create();
	assemble_prefab_node(*assembler, reg, e, inst.get_root());
	// unrotated: local X axis stays along +X
	BOOST_TEST(reg.get<scn::local_transform>(child_named(reg, e, "arm")).local[0][2] == 0.0f, boost::test_tools::tolerance(1e-4f));
}

BOOST_AUTO_TEST_CASE(NestedInstance_TransformRecordTouchesOnlyItsOwnField)
{
	put("base.prefab.desc", BASE_PREFAB);
	auto inst = parse(instance_with(on_arm(R"("component":"transform","path":"/position/1","value":4)")).c_str());
	entt::registry reg;
	auto e = reg.create();
	assemble_prefab_node(*assembler, reg, e, inst.get_root());
	auto arm = child_named(reg, e, "arm");
	BOOST_TEST((translation_of(reg, arm) == glm::vec3{ 5, 4, 0 })); // y replaced, x and z inherited
	BOOST_TEST(scale_x_of(reg, arm) == 2.0f, boost::test_tools::tolerance(1e-5f));
}

BOOST_AUTO_TEST_CASE(NestedInstance_OverrideMergeIsDeepForNestedObjects)
{
	put("base.prefab.desc", BASE_PREFAB);
	auto inst = parse(instance_with(R"({"target":[],"component":"stat","path":"/limits/max","value":20})").c_str());
	entt::registry reg;
	auto e = reg.create();
	assemble_prefab_node(*assembler, reg, e, inst.get_root());
	const auto& s = reg.get<test_util::stat_component>(e);
	BOOST_TEST(s.limit_max == 20);
	BOOST_TEST(s.limit_min == 1); // the sibling field of the nested object survives
	BOOST_TEST(s.hp == 10);
	BOOST_TEST(s.label == "base");
}

BOOST_AUTO_TEST_CASE(NestedInstance_RecordAtAMergePointReplacesNothingOutsideItsPointer)
{
	put("base.prefab.desc", BASE_PREFAB);
	// "" merges an object into the component; the keys it does not name keep their base value
	auto inst = parse(instance_with(R"({"target":[],"component":"stat","path":"","value":{"limits":{"min":3}}})").c_str());
	entt::registry reg;
	auto e = reg.create();
	assemble_prefab_node(*assembler, reg, e, inst.get_root());
	const auto& s = reg.get<test_util::stat_component>(e);
	BOOST_TEST(s.limit_min == 3);
	BOOST_TEST(s.limit_max == 10);
	BOOST_TEST(s.hp == 10);
}

BOOST_AUTO_TEST_CASE(ParentDescOverrides_MergeDeepWithTheSerializedParent)
{
	put("stat_a.desc", R"({"__type":"stat_desc","hp":5,"label":"A","limits":{"min":1,"max":10}})");
	auto prefab = parse(R"({"components":{"stat":{"__type":"stat_desc","__parent":"memory://t/stat_a.desc","limits":{"max":20}}}})");
	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, prefab, "r", res::tag{});
	const auto& s = reg.get<test_util::stat_component>(root);
	BOOST_TEST(s.limit_max == 20);
	BOOST_TEST(s.limit_min == 1);
	BOOST_TEST(s.label == "A");
}

BOOST_AUTO_TEST_CASE(NestedInstance_RecordOnAParentDescComponentEditsTheMergedData)
{
	put("stat_a.desc", R"({"__type":"stat_desc","hp":5,"label":"A","limits":{"min":1,"max":10}})");
	put("base.prefab.desc", R"({"__type":"prefab_desc","__version":3,"children":[
		{"__id":"00000000000000a1","name":"arm","components":{"stat":"memory://t/stat_a.desc"}}]})");
	auto inst = parse(instance_with(on_arm(R"("component":"stat","path":"/limits/max","value":30)")).c_str());
	entt::registry reg;
	auto e = reg.create();
	assemble_prefab_node(*assembler, reg, e, inst.get_root());
	const auto& s = reg.get<test_util::stat_component>(child_named(reg, e, "arm"));
	BOOST_TEST(s.limit_max == 30);
	BOOST_TEST(s.limit_min == 1);
	BOOST_TEST(s.hp == 5);
	BOOST_TEST(s.label == "A");
}

BOOST_AUTO_TEST_CASE(NestedInstance_RemoveComponentDropsItFromTheNode)
{
	put("base.prefab.desc", BASE_PREFAB);
	auto inst = parse(instance_with(on_arm(R"("op":"remove","component":"stat")")).c_str());
	entt::registry reg;
	auto e = reg.create();
	assemble_prefab_node(*assembler, reg, e, inst.get_root());
	BOOST_TEST(!reg.all_of<test_util::stat_component>(child_named(reg, e, "arm")));
	BOOST_TEST(reg.all_of<test_util::stat_component>(child_named(reg, e, "leg"))); // others untouched
}

BOOST_AUTO_TEST_CASE(NestedInstance_RemoveNodeDropsTheWholeSubtree)
{
	put("base.prefab.desc", BASE_PREFAB);
	auto inst = parse(instance_with(on_leg(R"("op":"remove")")).c_str());
	entt::registry reg;
	auto e = reg.create();
	assemble_prefab_node(*assembler, reg, e, inst.get_root());
	BOOST_TEST((child_names(reg, e) == std::vector<std::string>{ "arm", "Light" }));
}

BOOST_AUTO_TEST_CASE(NestedInstance_AddNodeAppendsUnderTheTargetNode)
{
	put("base.prefab.desc", BASE_PREFAB);
	auto inst = parse(instance_with(on_arm(R"("op":"add_node","value":{"__id":"00000000000000f2","name":"hand",
		"transform":{"position":[0,1,0]},"components":{"stat":{"__type":"stat_desc","hp":8}}})")).c_str());
	entt::registry reg;
	auto e = reg.create();
	assemble_prefab_node(*assembler, reg, e, inst.get_root());
	auto arm = child_named(reg, e, "arm");
	auto hand = child_named(reg, arm, "hand");
	BOOST_REQUIRE(reg.valid(hand));
	BOOST_TEST(reg.get<test_util::stat_component>(hand).hp == 8);
	BOOST_TEST((translation_of(reg, hand) == glm::vec3{ 0, 1, 0 }));
}

BOOST_AUTO_TEST_CASE(NestedInstance_AddNodeWithAnExistingIdMergesIntoThatNode)
{
	put("base.prefab.desc", BASE_PREFAB);
	auto inst = parse(instance_with(R"({"target":[],"op":"add_node","value":{"__id":"00000000000000a1","name":"arm",
		"transform":{"position":[9,0,0]}}})").c_str());
	entt::registry reg;
	auto e = reg.create();
	assemble_prefab_node(*assembler, reg, e, inst.get_root());
	BOOST_TEST((child_names(reg, e) == std::vector<std::string>{ "arm", "leg", "Light" }));
	auto arm = child_named(reg, e, "arm");
	BOOST_TEST((translation_of(reg, arm) == glm::vec3{ 9, 0, 0 }));
	BOOST_TEST(scale_x_of(reg, arm) == 2.0f, boost::test_tools::tolerance(1e-5f)); // what the JSON does not spell out stays
}

BOOST_AUTO_TEST_CASE(NestedInstance_RecordForAMissingNodeOrComponentIsSkipped)
{
	put("base.prefab.desc", BASE_PREFAB);
	auto inst = parse(instance_with(
		R"({"target":["00000000000000ff"],"component":"stat","path":"/hp","value":1},)"
		R"({"target":[],"component":"nope","path":"/x","value":1},)"
		R"({"target":[],"op":"remove","component":"nope"},)"
		+ on_arm(R"("component":"stat","path":"/hp","value":12)")).c_str());
	entt::registry reg;
	auto e = reg.create();
	BOOST_CHECK_NO_THROW(assemble_prefab_node(*assembler, reg, e, inst.get_root()));
	BOOST_TEST(reg.get<test_util::stat_component>(child_named(reg, e, "arm")).hp == 12); // the valid record still applies
}

BOOST_AUTO_TEST_CASE(StaleRecords_AreFound_ForANodeAndAComponentThePrefabHasNotGotAnyMore)
{
	put("base.prefab.desc", BASE_PREFAB);
	auto inst = parse(instance_with(
		R"({"target":["00000000000000ff"],"component":"stat","path":"/hp","value":1},)"
		R"({"target":[],"component":"nope","path":"/x","value":1},)"
		R"({"target":[],"op":"remove","component":"nope"},)"
		+ on_arm(R"("component":"stat","path":"/hp","value":12)")).c_str());
	const std::size_t records = inst.get_root().overrides.size();

	const auto stale = scn::find_stale_records(*assembler, inst.get_root());

	BOOST_REQUIRE_EQUAL(stale.size(), 3u);
	BOOST_TEST(stale[0].index == 0u);
	BOOST_TEST((stale[0].why == scn::stale_override::reason::node_gone));
	BOOST_TEST(stale[0].what.find("00000000000000ff") != std::string::npos);
	BOOST_TEST(stale[1].index == 1u);
	BOOST_TEST((stale[1].why == scn::stale_override::reason::component_gone));
	BOOST_TEST(stale[1].what.find("nope") != std::string::npos);
	BOOST_TEST(stale[2].index == 2u);
	BOOST_TEST((stale[2].why == scn::stale_override::reason::component_gone));
	BOOST_TEST(inst.get_root().overrides.size() == records); // finding changes nothing
}

BOOST_AUTO_TEST_CASE(StaleRecords_AnInstanceWhoseRecordsAllResolveHasNone)
{
	put("base.prefab.desc", BASE_PREFAB);
	auto inst = parse(INSTANCE_PREFAB);
	BOOST_TEST(scn::find_stale_records(*assembler, inst.get_root()).empty());
}

BOOST_AUTO_TEST_CASE(StaleRecords_ARecordOnANodeAnEarlierRecordAddsIsNotStale)
{
	put("base.prefab.desc", BASE_PREFAB);
	auto inst = parse(instance_with(
		R"({"target":[],"op":"add_node","value":{"__id":"00000000000000e1","name":"extra","components":{"stat":{"__type":"stat_desc","hp":1}}}},)"
		R"({"target":["00000000000000e1"],"component":"stat","path":"/hp","value":5})").c_str());
	BOOST_TEST(scn::find_stale_records(*assembler, inst.get_root()).empty());
}

BOOST_AUTO_TEST_CASE(StaleRecords_ARecordHandedToANestedInstanceIsJudgedThere)
{
	put("base.prefab.desc", BASE_PREFAB);
	put("mid.prefab.desc", R"({"__type":"prefab_desc","__version":3,"children":[
		{"__id":"00000000000000b1","name":"holder","components":{"base":"memory://t/base.prefab.desc"}}]})");
	auto outer = parse(R"({"__type":"prefab_desc","__version":3,
		"components":{"prefab_desc":{"__type":"prefab_desc","__parent":"memory://t/mid.prefab.desc"}},
		"overrides":[
			{"target":["00000000000000b1","00000000000000a1"],"component":"transform","path":"/position","value":[3,3,3]},
			{"target":["00000000000000b1","00000000000000ff"],"component":"stat","path":"/hp","value":1}]})");

	const auto stale = scn::find_stale_records(*assembler, outer.get_root());

	BOOST_REQUIRE_EQUAL(stale.size(), 1u);
	BOOST_TEST(stale[0].index == 1u); // its number among the records written here, not in the nested instance
	BOOST_TEST((stale[0].why == scn::stale_override::reason::node_gone));
}

BOOST_AUTO_TEST_CASE(StaleRecords_SeveralRecordsHandedToOneNestedInstance_AreEachReportedUnderTheirOwnNumber)
{
	put("base.prefab.desc", BASE_PREFAB);
	put("mid.prefab.desc", R"({"__type":"prefab_desc","__version":3,"children":[
		{"__id":"00000000000000b1","name":"holder","components":{"base":"memory://t/base.prefab.desc"}}]})");
	auto outer = parse(R"({"__type":"prefab_desc","__version":3,
		"components":{"prefab_desc":{"__type":"prefab_desc","__parent":"memory://t/mid.prefab.desc"}},
		"overrides":[
			{"target":["00000000000000b1","00000000000000ee"],"component":"stat","path":"/hp","value":1},
			{"target":["00000000000000b1","00000000000000a1"],"component":"stat","path":"/hp","value":2},
			{"target":["00000000000000b1"],"op":"remove","component":"nope"},
			{"target":["00000000000000b1","00000000000000ff"],"component":"stat","path":"/hp","value":3}]})");

	const auto stale = scn::find_stale_records(*assembler, outer.get_root());

	BOOST_REQUIRE_EQUAL(stale.size(), 3u);
	BOOST_TEST(stale[0].index == 0u);
	BOOST_TEST(stale[1].index == 2u);
	BOOST_TEST(stale[2].index == 3u);
}

BOOST_AUTO_TEST_CASE(StaleRecords_APrefabThatInstantiatesItself_StillReturns)
{
	// The loader already refuses the reference of a prefab to itself (APrefabThatRefersToItself_ReportsACycle...), so the
	// recursion stops there too; this pins that records reaching down through such a prefab do not hang the search.
	put("cycle.prefab.desc", R"({"__type":"prefab_desc","__version":3,"children":[
		{"__id":"00000000000000c1","name":"self","components":{"again":"memory://t/cycle.prefab.desc"}}]})");
	// records that reach down through the cycle, several to the same level
	auto outer = parse(R"({"__type":"prefab_desc","__version":3,
		"components":{"prefab_desc":{"__type":"prefab_desc","__parent":"memory://t/cycle.prefab.desc"}},
		"overrides":[
			{"target":["00000000000000c1","00000000000000c1","00000000000000c1","00000000000000ff"],"component":"stat","path":"/hp","value":1},
			{"target":["00000000000000c1","00000000000000c1","00000000000000c1","00000000000000fe"],"component":"stat","path":"/hp","value":2}]})");

	const auto stale = scn::find_stale_records(*assembler, outer.get_root());

	BOOST_TEST(stale.size() <= 2u); // the cycle is refused as in a spawn; what matters is that this returns
}

BOOST_AUTO_TEST_CASE(StaleRecords_PruneRemovesOnlyThem_AndTheRestStillApplies)
{
	put("base.prefab.desc", BASE_PREFAB);
	auto inst = parse(instance_with(
		R"({"target":["00000000000000ff"],"component":"stat","path":"/hp","value":1},)"
		R"({"target":[],"op":"remove","component":"nope"},)"
		+ on_arm(R"("component":"stat","path":"/hp","value":12)")).c_str());
	scn::prefab_desc::prefab_node node = inst.get_root();

	BOOST_TEST(scn::prune_stale_records(*assembler, node) == 2u);

	BOOST_REQUIRE_EQUAL(node.overrides.size(), 1u);
	BOOST_TEST(scn::find_stale_records(*assembler, node).empty());
	entt::registry reg;
	auto e = reg.create();
	assemble_prefab_node(*assembler, reg, e, node);
	BOOST_TEST(reg.get<test_util::stat_component>(child_named(reg, e, "arm")).hp == 12);
}

BOOST_AUTO_TEST_CASE(StaleRecords_RecordsOfAnInstanceWhosePrefabDidNotLoadAreUnjudged)
{
	auto inst = parse(R"({"__type":"prefab_desc","__version":3,
		"components":{"prefab_desc":{"__type":"prefab_desc","__parent":"memory://t/missing.prefab.desc"}},
		"overrides":[{"target":["00000000000000a1"],"component":"stat","path":"/hp","value":1},
			{"target":[],"component":"stat","path":"/hp","value":2}]})");
	std::vector<scn::stale_override> unjudged;

	const auto stale = scn::find_stale_records(*assembler, inst.get_root(), tag_of("inst.prefab.desc"), unjudged);

	BOOST_TEST(stale.empty());
	BOOST_TEST(unjudged.size() == 2u);
	scn::prefab_desc::prefab_node node = inst.get_root();
	BOOST_TEST(scn::prune_stale_records(*assembler, node) == 0u);
}

BOOST_AUTO_TEST_CASE(StaleRecords_WithTheFileNamedARecordMayInstantiateTheInstancesPrefabAgain)
{
	put("base.prefab.desc", BASE_PREFAB);
	auto inst = parse(instance_with(
		R"({"target":[],"op":"add_node","value":{"__id":"00000000000000e2","name":"again",)"
		R"("components":{"prefab_desc":{"__type":"prefab_desc","__parent":"memory://t/base.prefab.desc"}}}},)"
		R"({"target":["00000000000000e2","00000000000000a1"],"component":"stat","path":"/hp","value":7})").c_str());
	std::vector<scn::stale_override> unjudged;

	const auto stale = scn::find_stale_records(*assembler, inst.get_root(), tag_of("inst.prefab.desc"), unjudged);

	BOOST_TEST(stale.empty());
	BOOST_TEST(unjudged.empty());
}

BOOST_AUTO_TEST_CASE(StaleRecords_AnInstanceAddedInsideANestedInstance_IsJudgedAsASpawnBuildsIt)
{
	put("base.prefab.desc", BASE_PREFAB);
	put("mid.prefab.desc", R"({"__type":"prefab_desc","__version":3,"children":[
		{"__id":"00000000000000b1","name":"holder","components":{"base":"memory://t/base.prefab.desc"}}]})");
	// Below the arm of holder's base, an instance of that base again, and a record into it.
	auto outer = parse(R"({"__type":"prefab_desc","__version":3,
		"components":{"prefab_desc":{"__type":"prefab_desc","__parent":"memory://t/mid.prefab.desc"}},
		"overrides":[
			{"target":["00000000000000b1","00000000000000a1"],"op":"add_node","value":{"__id":"00000000000000e2","name":"again",
				"components":{"prefab_desc":{"__type":"prefab_desc","__parent":"memory://t/base.prefab.desc"}}}},
			{"target":["00000000000000b1","00000000000000a1","00000000000000e2","00000000000000a1"],
				"component":"stat","path":"/hp","value":7}]})");
	std::vector<scn::stale_override> unjudged;

	const auto stale = scn::find_stale_records(*assembler, outer.get_root(), tag_of("inst.prefab.desc"), unjudged);

	BOOST_TEST(stale.empty());
	BOOST_TEST(unjudged.empty());
	entt::registry reg;
	auto e = reg.create();
	assemble_prefab_node(*assembler, reg, e, outer.get_root());
	const auto again = child_named(reg, child_named(reg, child_named(reg, e, "holder"), "arm"), "again");
	BOOST_REQUIRE(reg.valid(again));
	BOOST_TEST(reg.get<test_util::stat_component>(child_named(reg, again, "arm")).hp == 7);
}

BOOST_AUTO_TEST_CASE(StaleRecords_AFieldGoneAndAnUnjudgedRecordOfOneNodeAreToldApart)
{
	put("base.prefab.desc", BASE_PREFAB);
	auto inst = parse(R"({"__type":"prefab_desc","__version":3,
		"components":{"prefab_desc":{"__type":"prefab_desc","__parent":"memory://t/base.prefab.desc"}},
		"children":[{"__id":"00000000000000f1","name":"ghost",
			"components":{"prefab_desc":{"__type":"prefab_desc","__parent":"memory://t/missing.prefab.desc"}}}],
		"overrides":[
			{"target":["00000000000000f1"],"component":"Light","path":"/gone","value":1,"version":1},
			{"target":["00000000000000a3"],"component":"Light","path":"/gone","value":1,"version":1}]})");
	std::vector<scn::stale_override> unjudged;

	const auto stale = scn::find_stale_records(*assembler, inst.get_root(), tag_of("inst.prefab.desc"), unjudged);

	BOOST_REQUIRE_EQUAL(stale.size(), 1u);
	BOOST_TEST(stale[0].index == 1u);
	BOOST_TEST((stale[0].why == scn::stale_override::reason::field_gone));
	BOOST_REQUIRE_EQUAL(unjudged.size(), 1u);
	BOOST_TEST(unjudged[0].index == 0u);
}

BOOST_AUTO_TEST_CASE(StaleRecords_AFieldTheTypeDoesNotHave_IsFoundAndPruned_AndTheOtherFieldsStay)
{
	put("base.prefab.desc", BASE_PREFAB);
	const std::string light = R"({"target":["00000000000000a3"],)";
	auto inst = parse(instance_with(
		light + R"("component":"Light","path":"/specular/0","value":0.5},)"
		+ light + R"("component":"Light","path":"/gone","value":1,"version":1},)"
		+ light + R"("component":"Light","path":"","value":{"ambient":[1,1,1,1],"gone":1},"version":1},)"
		+ light + R"("component":"extra","path":"","value":{"__type":"directional_light_desc","gone":1}},)"
		+ light + R"("component":"transform","path":"/position","value":[1,1,1]})").c_str());

	const auto stale = scn::find_stale_records(*assembler, inst.get_root());
	BOOST_REQUIRE_EQUAL(stale.size(), 2u);
	BOOST_TEST(stale[0].index == 1u);
	BOOST_TEST(stale[1].index == 2u);
	BOOST_TEST((stale[0].why == scn::stale_override::reason::field_gone));
	BOOST_TEST(stale[0].what.find("/gone") != std::string::npos, stale[0].what);

	scn::prefab_desc::prefab_node node = inst.get_root();
	BOOST_TEST(scn::prune_stale_records(*assembler, node) == 2u);
	BOOST_TEST(node.overrides.size() == 3u);
	BOOST_TEST(scn::find_stale_records(*assembler, node).empty());
}

BOOST_AUTO_TEST_CASE(StaleRecords_AFieldGoneBelowANestedInstance_IsReportedOnceUnderTheRecordsNumber)
{
	put("base.prefab.desc", BASE_PREFAB);
	put("mid.prefab.desc", R"({"__type":"prefab_desc","__version":3,"children":[
		{"__id":"00000000000000b1","name":"holder","components":{"base":"memory://t/base.prefab.desc"}}]})");
	auto outer = parse(R"({"__type":"prefab_desc","__version":3,
		"components":{"prefab_desc":{"__type":"prefab_desc","__parent":"memory://t/mid.prefab.desc"}},
		"overrides":[{"target":["00000000000000b1","00000000000000a3"],"component":"Light","path":"/gone","value":1,"version":1}]})");

	const auto stale = scn::find_stale_records(*assembler, outer.get_root());
	BOOST_REQUIRE_EQUAL(stale.size(), 1u);
	BOOST_TEST(stale[0].index == 0u);
	BOOST_TEST((stale[0].why == scn::stale_override::reason::field_gone));
}

BOOST_AUTO_TEST_CASE(NestedInstance_RecordsReachThroughAnInstanceInsideTheBase)
{
	put("base.prefab.desc", BASE_PREFAB);
	put("mid.prefab.desc", R"({"__type":"prefab_desc","__version":3,"children":[
		{"__id":"00000000000000b1","name":"holder","components":{"base":"memory://t/base.prefab.desc"}}]})");
	// [holder, arm] is a path through the instance of base that holder is
	auto outer = parse(R"({"__type":"prefab_desc","__version":3,
		"components":{"prefab_desc":{"__type":"prefab_desc","__parent":"memory://t/mid.prefab.desc"}},
		"overrides":[{"target":["00000000000000b1","00000000000000a1"],"component":"transform","path":"/position","value":[3,3,3]}]})");
	entt::registry reg;
	auto e = reg.create();
	assemble_prefab_node(*assembler, reg, e, outer.get_root());
	auto holder = child_named(reg, e, "holder");
	BOOST_REQUIRE(reg.valid(holder));
	BOOST_TEST((translation_of(reg, child_named(reg, holder, "arm")) == glm::vec3{ 3, 3, 3 }));
	BOOST_TEST((translation_of(reg, child_named(reg, holder, "leg")) == glm::vec3{ 0 }));
}

// #2021: a record on the ROOT of an instance that stands inside another prefab. squad holds robot under c1; the records are of
// a node that instantiates squad.
constexpr const char* ROBOT_PREFAB = R"({"__type":"prefab_desc","__version":3,
	"transform":{"position":[1,2,3],"rotation":[0,90,0],"scale":[2,2,2]},
	"components":{"stat":{"__type":"stat_desc","hp":10,"label":"robot","limits":{"min":1,"max":9}}},
	"children":[{"__id":"00000000000000a1","name":"arm","components":{"stat":{"__type":"stat_desc","hp":3,"label":"arm"}}}]})";
constexpr const char* SQUAD_PREFAB = R"({"__type":"prefab_desc","__version":3,"children":[
	{"__id":"00000000000000c1","name":"c1","components":{"body":"memory://t/robot.prefab.desc"}}]})";

std::string instance_of(std::string_view file, std::string_view records)
{
	return std::format(R"({{"__type":"prefab_desc","__version":3,
		"components":{{"prefab_desc":{{"__type":"prefab_desc","__parent":"memory://t/{}"}}}},"overrides":[{}]}})", file, records);
}

std::string on_c1(std::string_view body)
{
	return std::string(R"({"target":["00000000000000c1"],)") + std::string(body) + "}";
}

struct nested_root_fixture : prefab_fixture
{
	nested_root_fixture()
	{
		robot = put("robot.prefab.desc", ROBOT_PREFAB);
		put("squad.prefab.desc", SQUAD_PREFAB);
	}

	// The node c1 of an instance of squad with these records.
	entt::entity spawn_c1(std::string_view records)
	{
		const auto level = parse(instance_of("squad.prefab.desc", records).c_str());
		root = reg.create();
		assemble_prefab_node(*assembler, reg, root, level.get_root());
		const entt::entity c1 = child_named(reg, root, "c1");
		BOOST_REQUIRE(reg.valid(c1));
		return c1;
	}

	std::vector<scn::stale_override> stale(std::string_view records)
	{
		return scn::find_stale_records(*assembler, parse(instance_of("squad.prefab.desc", records).c_str()).get_root());
	}

	const test_util::stat_component& stat(entt::entity e)
	{
		BOOST_REQUIRE(reg.all_of<test_util::stat_component>(e));
		return reg.get<test_util::stat_component>(e);
	}

	res::tag robot;
	entt::registry reg;
	entt::entity root = entt::null;
};

BOOST_FIXTURE_TEST_SUITE(NestedInstanceRoot, nested_root_fixture)

BOOST_AUTO_TEST_CASE(ARecordOfSomeFields_KeepsTheOtherFieldsOfTheComponent)
{
	const auto& got = stat(spawn_c1(on_c1(R"("component":"stat","path":"","value":{"hp":5})")));
	BOOST_TEST(got.hp == 5);
	BOOST_TEST(got.label == "robot");
	BOOST_TEST(got.limit_min == 1);
	BOOST_TEST(got.limit_max == 9);
}

BOOST_AUTO_TEST_CASE(ARecordOfOneField_IsApplied)
{
	const std::string records = on_c1(R"("component":"stat","path":"/limits/max","value":20)");
	const auto& got = stat(spawn_c1(records));
	BOOST_TEST(got.limit_max == 20);
	BOOST_TEST(got.limit_min == 1);
	BOOST_TEST(got.hp == 10);
	BOOST_TEST(got.label == "robot");
	BOOST_TEST(stale(records).empty());
}

// Under the name of its type the lost fields were the defaults: nothing said that they were.
BOOST_AUTO_TEST_CASE(ARecordOfAComponentUnderTheNameOfItsType_KeepsItsOtherFields)
{
	put("robot.prefab.desc", R"({"__type":"prefab_desc","__version":3,
		"components":{"stat_desc":{"__type":"stat_desc","hp":10,"label":"robot"}}})");
	const auto& got = stat(spawn_c1(on_c1(R"("component":"stat_desc","path":"","value":{"hp":5})")));
	BOOST_TEST(got.hp == 5);
	BOOST_TEST(got.label == "robot");
}

BOOST_AUTO_TEST_CASE(TwoInstancesOfOnePrefab_KeepTheirRecordsApart)
{
	put("squad.prefab.desc", R"({"__type":"prefab_desc","__version":3,"children":[
		{"__id":"00000000000000c1","name":"c1","components":{"body":"memory://t/robot.prefab.desc"}},
		{"__id":"00000000000000c2","name":"c2","components":{"body":"memory://t/robot.prefab.desc"}}]})");
	const std::string second = R"({"target":["00000000000000c2"],"component":"stat","path":"","value":{"label":"second"}})";
	const auto& first = stat(spawn_c1(on_c1(R"("component":"stat","path":"","value":{"hp":5})") + "," + second));
	BOOST_TEST(first.hp == 5);
	BOOST_TEST(first.label == "robot");
	const auto& other = stat(child_named(reg, root, "c2"));
	BOOST_TEST(other.hp == 10);
	BOOST_TEST(other.label == "second");

	// Nor do they reach the prefabs: the next instance has none of them.
	const auto& again = stat(spawn_c1(""));
	BOOST_TEST(again.hp == 10);
	BOOST_TEST(again.label == "robot");
}

BOOST_AUTO_TEST_CASE(ARecordReachesARootTwoInstancesDown)
{
	put("army.prefab.desc", R"({"__type":"prefab_desc","__version":3,"children":[
		{"__id":"00000000000000d1","name":"d1","components":{"group":"memory://t/squad.prefab.desc"}}]})");
	const auto level = parse(instance_of("army.prefab.desc",
		R"({"target":["00000000000000d1","00000000000000c1"],"component":"stat","path":"","value":{"hp":5}})").c_str());
	root = reg.create();
	assemble_prefab_node(*assembler, reg, root, level.get_root());
	const auto& got = stat(child_named(reg, child_named(reg, root, "d1"), "c1"));
	BOOST_TEST(got.hp == 5);
	BOOST_TEST(got.label == "robot");
	BOOST_TEST(scn::find_stale_records(*assembler, level.get_root()).empty());
}

BOOST_AUTO_TEST_CASE(TheOuterFilesRecord_WinsOverTheOneOfThePrefabBetween)
{
	put("squad.prefab.desc", R"({"__type":"prefab_desc","__version":3,"children":[
		{"__id":"00000000000000c1","name":"c1","components":{"body":"memory://t/robot.prefab.desc"},
		 "overrides":[{"target":[],"component":"stat","path":"","value":{"hp":7,"label":"squad"}}]}]})");
	const auto& got = stat(spawn_c1(on_c1(R"("component":"stat","path":"","value":{"hp":5})")));
	BOOST_TEST(got.hp == 5);
	BOOST_TEST(got.label == "squad");
	BOOST_TEST(got.limit_max == 9);
}

BOOST_AUTO_TEST_CASE(AComponentTheNodeSpellsOutItself_StillReplacesThePrefabs_AndIsEditedByTheRecord)
{
	put("squad.prefab.desc", R"({"__type":"prefab_desc","__version":3,"children":[
		{"__id":"00000000000000c1","name":"c1","components":{"body":"memory://t/robot.prefab.desc",
			"stat":{"__type":"stat_desc","label":"own"}}}]})");
	const auto& got = stat(spawn_c1(on_c1(R"("component":"stat","path":"/hp","value":5)")));
	BOOST_TEST(got.hp == 5);
	BOOST_TEST(got.label == "own");
	BOOST_TEST(got.limit_max == 0);
}

BOOST_AUTO_TEST_CASE(ARecordThatRemovesAComponentOfThePrefab_RemovesIt)
{
	const std::string records = on_c1(R"("op":"remove","component":"stat")");
	const entt::entity c1 = spawn_c1(records);
	BOOST_TEST(!reg.all_of<test_util::stat_component>(c1));
	BOOST_TEST(reg.valid(child_named(reg, c1, "arm")));
	BOOST_TEST(stale(records).empty());
}

BOOST_AUTO_TEST_CASE(AComponentThePrefabDoesNotHave_IsAddedByAWholeRecord_AndAFieldOfItIsStale)
{
	put("robot.prefab.desc", R"({"__type":"prefab_desc","__version":3})");
	const auto& got = stat(spawn_c1(on_c1(R"("component":"stat","path":"","value":{"__type":"stat_desc","hp":5})")));
	BOOST_TEST(got.hp == 5);
	BOOST_TEST(got.label == "default");

	const auto gone = stale(on_c1(R"("component":"stat","path":"/hp","value":5)"));
	BOOST_REQUIRE_EQUAL(gone.size(), 1u);
	BOOST_TEST(gone[0].index == 0u);
	BOOST_TEST((gone[0].why == scn::stale_override::reason::component_gone));
	BOOST_TEST(gone[0].what.find("'c1'") != std::string::npos, gone[0].what);
}

BOOST_AUTO_TEST_CASE(ATransformRecordOfOneField_KeepsTheRestOfThePrefabsPlacement)
{
	const entt::entity c1 = spawn_c1(on_c1(R"("component":"transform","path":"","value":{"position":[7,0,0]})"));
	BOOST_TEST((translation_of(reg, c1) == glm::vec3{ 7, 0, 0 }));
	BOOST_TEST(scale_x_of(reg, c1) == 2.0f, boost::test_tools::tolerance(1e-5f));
}

BOOST_AUTO_TEST_CASE(ATransformRecord_MovesANodeThatSpellsOutItsPlace)
{
	put("squad.prefab.desc", R"({"__type":"prefab_desc","__version":3,"children":[
		{"__id":"00000000000000c1","name":"c1","transform":{"position":[4,4,4],"scale":[3,3,3]},
		 "components":{"body":"memory://t/robot.prefab.desc"}}]})");
	const entt::entity c1 = spawn_c1(on_c1(R"("component":"transform","path":"/position","value":[7,0,0])"));
	BOOST_TEST((translation_of(reg, c1) == glm::vec3{ 7, 0, 0 }));
	BOOST_TEST(scale_x_of(reg, c1) == 3.0f, boost::test_tools::tolerance(1e-5f));
}

// What the migration of a v2 file writes for a child that was laid over the prefab's own.
BOOST_AUTO_TEST_CASE(AnAddNodeRecordOverTheNode_MergesIntoThePrefabsComponent)
{
	const auto& got = stat(spawn_c1(R"({"target":[],"op":"add_node","value":{"__id":"00000000000000c1","name":"c1",
		"components":{"stat":{"__type":"stat_desc","hp":5}}}})"));
	BOOST_TEST(got.hp == 5);
	BOOST_TEST(got.label == "robot");
}

BOOST_AUTO_TEST_CASE(AnAddNodeRecordOverTheNode_MergesItsChildrenIntoThoseOfThePrefab_AndAddsTheNewOnes)
{
	const entt::entity c1 = spawn_c1(R"({"target":[],"op":"add_node","value":{"__id":"00000000000000c1","name":"c1","transform":{"position":[7,0,0]},
		"children":[{"__id":"00000000000000a1","name":"arm","components":{"stat":{"__type":"stat_desc","hp":4}}},
			{"__id":"00000000000000a9","name":"tail"}]}})");
	auto names = child_names(reg, c1);
	std::ranges::sort(names);
	BOOST_TEST((names == std::vector<std::string>{ "arm", "tail" }));
	const auto& arm = stat(child_named(reg, c1, "arm"));
	BOOST_TEST(arm.hp == 4);
	BOOST_TEST(arm.label == "arm");
	BOOST_TEST((translation_of(reg, c1) == glm::vec3{ 7, 0, 0 }));
	BOOST_TEST(scale_x_of(reg, c1) == 2.0f, boost::test_tools::tolerance(1e-5f));
}

BOOST_AUTO_TEST_CASE(ARecordThatPutsAnotherPrefabInPlaceOfTheReference_StillDoes)
{
	put("tank.prefab.desc", R"({"__type":"prefab_desc","__version":3,"components":{"stat":{"__type":"stat_desc","hp":70,"label":"tank"}}})");
	const auto& got = stat(spawn_c1(on_c1(R"("component":"body","path":"","value":"memory://t/tank.prefab.desc")") + ","
		+ on_c1(R"("component":"stat","path":"","value":{"hp":5})")));
	BOOST_TEST(got.hp == 5);
	BOOST_TEST(got.label == "tank");
}

BOOST_AUTO_TEST_CASE(AReloadOfThePrefab_KeepsTheEditAndFollowsTheOtherFields)
{
	const entt::entity c1 = spawn_c1(on_c1(R"("component":"stat","path":"","value":{"hp":5})"));
	put("robot.prefab.desc", R"({"__type":"prefab_desc","__version":3,
		"components":{"stat":{"__type":"stat_desc","hp":11,"label":"robot v2","limits":{"min":2,"max":8}}}})");
	rs->signal_changed(robot);
	pump();
	scn::trigger_hot_reload(*assembler, reg, require_loaded<desc::desc_base>(robot));
	BOOST_REQUIRE((child_named(reg, root, "c1") == c1));
	const auto& got = stat(c1);
	BOOST_TEST(got.hp == 5);
	BOOST_TEST(got.label == "robot v2");
	BOOST_TEST(got.limit_max == 8);
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_AUTO_TEST_CASE(Instance_NodeReferencingAPrefabByStringAppliesItsOwnRecords)
{
	put("base.prefab.desc", BASE_PREFAB);
	// the level-style instance: a node with a plain reference to the prefab and records of its own
	auto level = parse(R"({"__type":"prefab_desc","__version":3,"children":[
		{"__id":"00000000000000c1","name":"inst","transform":{"position":[0,0,2]},
		 "components":{"base":"memory://t/base.prefab.desc"},
		 "overrides":[
			{"target":["00000000000000a2"],"component":"stat","path":"/hp","value":40},
			{"target":["00000000000000a1"],"component":"transform","path":"/scale","value":[1,1,1]}]},
		{"__id":"00000000000000c2","name":"plain","components":{"base":"memory://t/base.prefab.desc"}}]})");
	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, level, "level", res::tag{});

	auto inst = child_named(reg, root, "inst");
	auto plain = child_named(reg, root, "plain");
	BOOST_REQUIRE(reg.valid(inst) && reg.valid(plain));
	BOOST_TEST((translation_of(reg, inst) == glm::vec3{ 0, 0, 2 })); // the node keeps its own transform
	BOOST_TEST(reg.get<test_util::stat_component>(child_named(reg, inst, "leg")).hp == 40);
	BOOST_TEST(scale_x_of(reg, child_named(reg, inst, "arm")) == 1.0f, boost::test_tools::tolerance(1e-5f));
	// the other instance of the same prefab is not affected
	BOOST_TEST(reg.get<test_util::stat_component>(child_named(reg, plain, "leg")).hp == 4);
	BOOST_TEST(scale_x_of(reg, child_named(reg, plain, "arm")) == 2.0f, boost::test_tools::tolerance(1e-5f));
}

BOOST_AUTO_TEST_CASE(HotReload_InstanceKeepsItsRecordsWhenTheBaseChanges)
{
	auto base_tag = put("base.prefab.desc", BASE_PREFAB);
	auto level = parse(R"({"__type":"prefab_desc","__version":3,"children":[
		{"__id":"00000000000000c1","name":"inst","components":{"base":"memory://t/base.prefab.desc"},
		 "overrides":[{"target":["00000000000000a2"],"component":"stat","path":"/hp","value":40}]}]})");
	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, level, "level", res::tag{});
	auto inst = child_named(reg, root, "inst");
	BOOST_REQUIRE(reg.valid(inst));
	auto leg = child_named(reg, inst, "leg");
	BOOST_REQUIRE(reg.valid(leg));

	put("base.prefab.desc", R"({"__type":"prefab_desc","__version":3,"children":[
		{"__id":"00000000000000a2","name":"leg","components":{"stat":{"__type":"stat_desc","hp":44,"label":"v2"}}}]})");
	rs->signal_changed(base_tag);
	pump();
	scn::trigger_hot_reload(*assembler, reg, require_loaded<desc::desc_base>(base_tag));

	BOOST_TEST((child_named(reg, inst, "leg") == leg));
	BOOST_TEST(reg.get<test_util::stat_component>(leg).hp == 40);          // the record still wins over the new base value
	BOOST_TEST(reg.get<test_util::stat_component>(leg).label == "v2");     // what it does not touch follows the base
	BOOST_TEST(!reg.valid(child_named(reg, inst, "arm")));                 // dropped from the base
}

// Review of #1310: the copy an instance keeps for a hot reload has the version of its records too, or a record written against
// an older version of its type would be applied at its old path once the prefab changes.
BOOST_AUTO_TEST_CASE(HotReload_ARecordOfAnOlderTypeVersion_StillFollowsTheSteps)
{
	descs->register_migration("stat_desc", 1, [](boost::json::object& o) {
		if (const auto it = o.find("health"); it != o.end()) {
			boost::json::value moved = it->value();
			o.erase(it);
			o["hp"] = std::move(moved);
		}
	});
	auto base_tag = put("base.prefab.desc", BASE_PREFAB);
	auto level = parse(R"({"__type":"prefab_desc","__version":5,"children":[
		{"__id":"00000000000000c1","name":"inst","components":{"base":"memory://t/base.prefab.desc"},
		 "overrides":[{"target":["00000000000000a2"],"component":"stat","path":"/health","value":40,"version":1}]}]})");
	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, level, "level", res::tag{});
	auto inst = child_named(reg, root, "inst");
	BOOST_REQUIRE(reg.valid(inst));
	auto leg = child_named(reg, inst, "leg");
	BOOST_REQUIRE(reg.valid(leg));
	BOOST_TEST(reg.get<test_util::stat_component>(leg).hp == 40);

	put("base.prefab.desc", R"({"__type":"prefab_desc","__version":5,"children":[
		{"__id":"00000000000000a2","name":"leg","components":{"stat":{"__type":"stat_desc","__version":2,"hp":44,"label":"v2"}}}]})");
	rs->signal_changed(base_tag);
	pump();
	scn::trigger_hot_reload(*assembler, reg, require_loaded<desc::desc_base>(base_tag));

	BOOST_TEST(reg.get<test_util::stat_component>(leg).hp == 40);
	BOOST_TEST(reg.get<test_util::stat_component>(leg).label == "v2");
}

// Review of #1310: a record the steps of its type cannot follow (here: through an index) may still work as written, so it is
// reported but not pruned; one without a version whose field is gone is.
BOOST_AUTO_TEST_CASE(PruneStaleRecords_KeepsARecordTheStepsCannotFollow)
{
	descs->register_migration("stat_desc", 1, [](boost::json::object&) {});
	put("base.prefab.desc", BASE_PREFAB);
	auto inst = parse(instance_with(on_arm(R"("component":"stat","path":"/limits/0","value":1,"version":1)")).c_str());

	const auto stale = scn::find_stale_records(*assembler, inst.get_root());
	BOOST_REQUIRE_EQUAL(stale.size(), 1u);
	BOOST_TEST((stale[0].why == scn::stale_override::reason::not_migrated));

	scn::prefab_desc::prefab_node node = inst.get_root();
	BOOST_TEST(scn::prune_stale_records(*assembler, node) == 0u);
	BOOST_TEST(node.overrides.size() == 1u);
}

// ---------------------------------------------------------------- records on disk

BOOST_AUTO_TEST_CASE(Records_AreWrittenCanonicalAndSurviveAReload)
{
	// written in a scrambled order; later records at a pointer replace the earlier ones below it
	auto d = parse(R"({"__type":"prefab_desc","__version":3,"children":[
		{"__id":"00000000000000c1","name":"inst","components":{"base":"memory://t/base.prefab.desc"},"overrides":[
			{"target":["00000000000000a1"],"component":"stat","path":"/limits/max","value":5},
			{"target":["00000000000000a1"],"component":"transform","path":"/scale","value":[1,1,1]},
			{"target":[],"component":"stat","path":"/hp","value":1},
			{"target":["00000000000000a1"],"component":"stat","path":"/limits","value":{"min":0,"max":9}},
			{"target":[],"component":"stat","path":"/hp","value":2},
			{"target":["00000000000000a2"],"component":"stat","path":"/hp","value":3},
			{"target":["00000000000000a2"],"op":"remove","component":"stat"},
			{"target":["00000000000000a3"],"component":"transform","path":"/position","value":[1,1,1]},
			{"target":["00000000000000a3"],"op":"remove"}]}]})");
	json::object out;
	d.serialize(out);
	const auto& records = out.at("children").as_array()[0].at("overrides").as_array();

	std::vector<std::string> summary;
	for (const auto& r : records) {
		const auto& o = r.as_object();
		std::string line = std::to_string(o.at("target").as_array().size());
		line += std::string(" ") + std::string(o.contains("op") ? std::string(o.at("op").as_string()) : "set");
		line += std::string(" ") + std::string(o.contains("component") ? std::string(o.at("component").as_string()) : "-");
		line += std::string(" ") + std::string(o.contains("path") ? std::string(o.at("path").as_string()) : "-");
		summary.push_back(line);
	}
	BOOST_TEST((summary == std::vector<std::string>{
		"0 set stat /hp",           // the later /hp won, the earlier one is gone
		"1 set stat /limits",       // absorbed /limits/max
		"1 set transform /scale",
		"1 set stat /hp",           // a remove never absorbs anything: it stays after the run it follows
		"1 remove stat -",
		"1 set transform /position",
		"1 remove - -",
	}));
	BOOST_TEST(records[0].at("value").to_number<int>() == 2);
	BOOST_TEST(records[0].at("target").as_array().empty());

	// canonical output is a fixed point of load and save
	scn::prefab_desc again;
	again.deserialize(*descs, out);
	pump();
	json::object second;
	again.serialize(second);
	BOOST_TEST((json::value(out) == json::value(second)));
}

// The records of the instance node "inst" after a save, as a list of "op target-size component path".
std::vector<json::value> saved_records(prefab_fixture& f, const char* overrides)
{
	auto d = f.parse((std::string(R"({"__type":"prefab_desc","__version":3,"children":[
		{"__id":"00000000000000c1","name":"inst","components":{"base":"memory://t/base.prefab.desc"},"overrides":[)") + overrides + "]}]}").c_str());
	json::object out;
	d.serialize(out);
	const auto& records = out.at("children").as_array()[0].at("overrides").as_array();
	return { records.begin(), records.end() };
}

BOOST_AUTO_TEST_CASE(Records_RemoveAfterAddNodeKeepsBothBecauseAddNodeMayMerge)
{
	// add_node of an existing id merges into the base's node; the remove after it must still delete that node
	auto records = saved_records(*this, R"(
		{"target":[],"op":"add_node","value":{"__id":"00000000000000a1","name":"arm","transform":{"position":[1,0,0]}}},
		{"target":["00000000000000a1"],"component":"transform","path":"/position","value":[2,0,0]},
		{"target":["00000000000000a1"],"op":"remove"})");
	BOOST_REQUIRE(records.size() == 3u);
	BOOST_TEST(records[0].at("op").as_string() == "add_node");
	BOOST_TEST(records[2].at("op").as_string() == "remove");
}

BOOST_AUTO_TEST_CASE(Records_TwoAddNodesOfOneIdAreBothKept)
{
	auto records = saved_records(*this, R"(
		{"target":[],"op":"add_node","value":{"__id":"00000000000000a1","name":"arm","transform":{"position":[1,0,0]}}},
		{"target":[],"op":"add_node","value":{"__id":"00000000000000a1","name":"arm","transform":{"scale":[3,3,3]}}})");
	BOOST_TEST(records.size() == 2u);
}

BOOST_AUTO_TEST_CASE(Records_OrderAgainstRemoveAndAddNodeIsNotChangedBySorting)
{
	auto records = saved_records(*this, R"(
		{"target":["00000000000000a1"],"op":"remove"},
		{"target":[],"op":"add_node","value":{"__id":"00000000000000a1","name":"arm"}},
		{"target":["00000000000000b1","00000000000000b2"],"component":"transform","path":"/position","value":[2,0,0]},
		{"target":["00000000000000b1"],"op":"add_node","value":{"__id":"00000000000000b2","name":"x","transform":{"position":[1,0,0]}}})");
	BOOST_REQUIRE(records.size() == 4u);
	BOOST_TEST(records[0].at("op").as_string() == "remove");
	BOOST_TEST(records[1].at("op").as_string() == "add_node");
	BOOST_TEST(records[2].at("component").as_string() == "transform"); // before the merging add_node, as written
	BOOST_TEST(records[3].at("op").as_string() == "add_node");
}

BOOST_AUTO_TEST_CASE(Records_ArrayPointersAreNeitherCollapsedNorReordered)
{
	auto records = saved_records(*this, R"(
		{"target":[],"component":"stat","path":"/list/-","value":1},
		{"target":[],"component":"stat","path":"/list/-","value":2},
		{"target":[],"component":"stat","path":"/list/10","value":3},
		{"target":[],"component":"stat","path":"/list/2","value":4})");
	BOOST_REQUIRE(records.size() == 4u);
	BOOST_TEST(records[0].at("value").to_number<int>() == 1);
	BOOST_TEST(records[1].at("value").to_number<int>() == 2);
	BOOST_TEST(records[2].at("path").as_string() == "/list/10");
	BOOST_TEST(records[3].at("path").as_string() == "/list/2");
}

BOOST_AUTO_TEST_CASE(Records_AParentPointerDoesNotAbsorbAcrossARemove)
{
	auto records = saved_records(*this, R"(
		{"target":[],"component":"stat","path":"/limits/max","value":5},
		{"target":[],"op":"remove","component":"stat"},
		{"target":[],"component":"stat","path":"","value":{"__type":"stat_desc"}},
		{"target":[],"component":"stat","path":"/limits","value":{"min":1}})");
	BOOST_TEST(records.size() == 4u);
}

BOOST_AUTO_TEST_CASE(Records_PreserveTheOrderOfMergeAndPointerRecordsOfOneComponent)
{
	auto d = parse(R"({"__type":"prefab_desc","__version":3,"children":[
		{"__id":"00000000000000c1","name":"inst","components":{"base":"memory://t/base.prefab.desc"},"overrides":[
			{"target":[],"component":"stat","path":"/hp","value":1},
			{"target":[],"component":"stat","path":"","value":{"hp":2,"label":"m"}}]}]})");
	json::object out;
	d.serialize(out);
	const auto& records = out.at("children").as_array()[0].at("overrides").as_array();
	BOOST_REQUIRE(records.size() == 2u);
	BOOST_TEST(records[0].at("path").as_string() == "/hp"); // sorting by path would put the merge first and change the result
	BOOST_TEST(records[1].at("path").as_string() == "");
}

BOOST_AUTO_TEST_CASE(Records_MalformedOnesAreSkippedOnLoad)
{
	auto d = parse(R"({"__type":"prefab_desc","__version":3,"children":[
		{"__id":"00000000000000c1","name":"inst","overrides":[
			5,
			{"target":["zz"],"component":"stat","path":"/hp","value":1},
			{"target":[],"component":"stat","path":"/hp"},
			{"target":[],"op":"explode"},
			{"target":[],"op":"add_node","value":3},
			{"target":[],"component":"stat","path":"/hp","value":1}]}]})");
	BOOST_TEST(d.get_root().children[0].overrides.size() == 1u);
}

// ---------------------------------------------------------------- migration of the v2 instance form

BOOST_AUTO_TEST_CASE(Migration_NestedInstanceLayerBecomesRecords)
{
	// v2: the instance carried a node tree matched against the base by id
	auto migrated = parse_migrated(R"({"__type":"prefab_desc","__version":2,
		"components":{"prefab_desc":{"__type":"prefab_desc","__parent":"memory://t/base.prefab.desc"},
			"stat":{"__type":"stat_desc","hp":99}},
		"children":[
			{"__id":"00000000000000a1","name":"arm","transform":{"position":[7,0,0]},
			 "components":{"stat":{"__type":"stat_desc","hp":30}}},
			{"__id":"00000000000000e1","name":"extra","components":{"stat":{"__type":"stat_desc","hp":1}}}]})");
	BOOST_TEST(migrated.at("__version").as_int64() == 5);
	BOOST_TEST(!migrated.contains("children"));
	BOOST_TEST(migrated.at("components").as_object().size() == 1u); // only the reference stays a component
	const auto& records = migrated.at("overrides").as_array();
	BOOST_REQUIRE(records.size() == 3u);
	BOOST_TEST(records[0].at("component").as_string() == "stat");
	BOOST_TEST(records[0].at("path").as_string() == "");
	BOOST_TEST(records[1].at("op").as_string() == "add_node");
	BOOST_TEST(records[1].at("value").at("__id").as_string() == "00000000000000a1");

	// and it builds the tree the v2 layer produced
	put("base.prefab.desc", BASE_PREFAB);
	scn::prefab_desc inst;
	inst.deserialize(*descs, migrated);
	pump();
	entt::registry reg;
	auto e = reg.create();
	assemble_prefab_node(*assembler, reg, e, inst.get_root());

	const auto& stat = reg.get<test_util::stat_component>(e);
	BOOST_TEST(stat.hp == 99);
	BOOST_TEST(stat.label == "base");
	BOOST_TEST(stat.limit_max == 10);
	BOOST_TEST((child_names(reg, e) == std::vector<std::string>{ "arm", "leg", "Light", "extra" }));
	auto arm = child_named(reg, e, "arm");
	BOOST_TEST((translation_of(reg, arm) == glm::vec3{ 7, 0, 0 }));
	BOOST_TEST(scale_x_of(reg, arm) == 2.0f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(reg.get<test_util::stat_component>(arm).hp == 30);
	BOOST_TEST(reg.get<test_util::stat_component>(child_named(reg, e, "extra")).hp == 1);
}

BOOST_AUTO_TEST_CASE(Migration_VersionTwoFileWithoutAnInstanceOnlyGetsTheNewVersion)
{
	const char* text = R"({"__type":"prefab_desc","__version":2,"children":[
		{"__id":"00000000000000aa","name":"a","transform":{"position":[1,0,0]}}]})";
	auto migrated = parse_migrated(text);
	BOOST_TEST(migrated.at("__version").as_int64() == 5);
	auto expected = json::parse(text).as_object();
	expected["__version"] = 5;
	BOOST_TEST(json::value(migrated) == json::value(expected));
}

BOOST_AUTO_TEST_CASE(Migration_AnOverlayChildThatIsAnInstanceIsMigratedToo)
{
	auto migrated = parse_migrated(R"({"__type":"prefab_desc","__version":2,
		"components":{"prefab_desc":{"__type":"prefab_desc","__parent":"memory://t/base.prefab.desc"}},
		"children":[{"__id":"00000000000000e1","name":"holder","components":{
			"prefab_desc":{"__type":"prefab_desc","__parent":"memory://t/base.prefab.desc"},
			"stat":{"__type":"stat_desc","hp":5}}}]})");
	const auto& records = migrated.at("overrides").as_array();
	BOOST_REQUIRE(records.size() == 1u);
	const auto& holder = records[0].at("value").as_object();
	BOOST_TEST(holder.at("components").as_object().size() == 1u);        // only the reference is left
	BOOST_REQUIRE(holder.contains("overrides"));
	BOOST_TEST(holder.at("overrides").as_array()[0].at("component").as_string() == "stat");
}

BOOST_AUTO_TEST_CASE(Migration_KeepsRecordsAlreadyOnTheNodeAndReplacesWithAStringReference)
{
	put("stat_a.desc", R"({"__type":"stat_desc","hp":5,"label":"A"})");
	put("base.prefab.desc", BASE_PREFAB);
	auto migrated = parse_migrated(R"({"__type":"prefab_desc","__version":2,
		"components":{"prefab_desc":{"__type":"prefab_desc","__parent":"memory://t/base.prefab.desc"},
			"stat":"memory://t/stat_a.desc"},
		"overrides":[{"target":[],"component":"stat","path":"/hp","value":1}]})");
	const auto& records = migrated.at("overrides").as_array();
	BOOST_REQUIRE(records.size() == 2u);
	BOOST_TEST(records[0].at("path").as_string() == "/hp");
	BOOST_TEST(records[1].at("path").as_string() == "");

	scn::prefab_desc inst;
	inst.deserialize(*descs, migrated);
	pump();
	entt::registry reg;
	auto e = reg.create();
	assemble_prefab_node(*assembler, reg, e, inst.get_root());
	const auto& s = reg.get<test_util::stat_component>(e);
	BOOST_TEST(s.hp == 5);          // the string reference replaced the base's component (v2 did the same)
	BOOST_TEST(s.label == "A");
}

BOOST_AUTO_TEST_CASE(NestedInstance_MalformedTransformRecordsAreSkipped)
{
	put("base.prefab.desc", BASE_PREFAB);
	auto inst = parse(instance_with(
		on_arm(R"("component":"transform","path":"/position","value":[1,2])") + ","
		+ on_arm(R"("component":"transform","path":"/position/1","value":"x")") + ","
		+ on_arm(R"("component":"transform","path":"","value":{"scale":"big"})")).c_str());
	entt::registry reg;
	auto e = reg.create();
	BOOST_CHECK_NO_THROW(assemble_prefab_node(*assembler, reg, e, inst.get_root()));
	auto arm = child_named(reg, e, "arm");
	BOOST_TEST((translation_of(reg, arm) == glm::vec3{ 5, 0, 0 }));
	BOOST_TEST(scale_x_of(reg, arm) == 2.0f, boost::test_tools::tolerance(1e-5f));
}

// ---------------------------------------------------------------- placement of an instance

constexpr const char* LEVEL_WITH_INSTANCE = R"({"__type":"prefab_desc","__version":3,"children":[
	{"__id":"00000000000000c1","name":"inst","components":{"base":"memory://t/base.prefab.desc"}}]})";

BOOST_AUTO_TEST_CASE(Instance_WithoutATransformIsPlacedByThePrefabRoot)
{
	put("base.prefab.desc", BASE_PREFAB);
	auto level = parse(LEVEL_WITH_INSTANCE);
	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, level, "level", res::tag{});
	BOOST_TEST((translation_of(reg, child_named(reg, root, "inst")) == glm::vec3{ 1, 2, 3 }));
}

BOOST_AUTO_TEST_CASE(Instance_DraggedToTheOriginStaysThereAfterSaveAndReload)
{
	put("base.prefab.desc", BASE_PREFAB); // its root sits at 1, 2, 3
	auto level = parse(LEVEL_WITH_INSTANCE);
	level.get_root().children[0].has_transform = true; // what the editor does when the node is moved; position stays 0

	json::object out;
	level.serialize(out);
	const auto& saved = out.at("children").as_array()[0].as_object();
	BOOST_REQUIRE(saved.contains("transform"));
	BOOST_TEST(saved.at("transform").as_object().empty());

	scn::prefab_desc again;
	again.deserialize(*descs, out);
	pump();
	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, again, "level", res::tag{});
	BOOST_TEST((translation_of(reg, child_named(reg, root, "inst")) == glm::vec3{ 0 }));
}

BOOST_AUTO_TEST_CASE(Instance_RootTransformRecordPlacesItUnlessTheNodeHasItsOwnTransform)
{
	put("base.prefab.desc", BASE_PREFAB);
	auto level = parse(R"({"__type":"prefab_desc","__version":3,"children":[
		{"__id":"00000000000000c1","name":"recorded","components":{"base":"memory://t/base.prefab.desc"},
		 "overrides":[{"target":[],"component":"transform","path":"/position","value":[0,0,7]}]},
		{"__id":"00000000000000c2","name":"placed","transform":{"position":[0,5,0]},"components":{"base":"memory://t/base.prefab.desc"},
		 "overrides":[{"target":[],"component":"transform","path":"/position","value":[0,0,7]}]}]})");
	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, level, "level", res::tag{});
	BOOST_TEST((translation_of(reg, child_named(reg, root, "recorded")) == glm::vec3{ 0, 0, 7 }));
	BOOST_TEST((translation_of(reg, child_named(reg, root, "placed")) == glm::vec3{ 0, 5, 0 })); // the node's own transform wins
}

BOOST_AUTO_TEST_CASE(HotReload_InstanceFollowsAChangedPrefabRootTransform)
{
	auto base_tag = put("base.prefab.desc", BASE_PREFAB);
	auto level = parse(LEVEL_WITH_INSTANCE);
	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, level, "level", res::tag{});
	auto inst = child_named(reg, root, "inst");
	BOOST_REQUIRE((translation_of(reg, inst) == glm::vec3{ 1, 2, 3 }));

	put("base.prefab.desc", R"({"__type":"prefab_desc","__version":3,"transform":{"position":[9,9,9]}})");
	rs->signal_changed(base_tag);
	pump();
	scn::trigger_hot_reload(*assembler, reg, require_loaded<desc::desc_base>(base_tag));
	BOOST_TEST((translation_of(reg, inst) == glm::vec3{ 9, 9, 9 }));
}

BOOST_AUTO_TEST_CASE(Migration_ARecordedInstanceIsLeftAlone)
{
	const std::string text = instance_with(on_arm(R"("component":"stat","path":"/hp","value":1)"));
	auto migrated = parse_migrated(text);
	BOOST_TEST(json::value(migrated.at("overrides")) == json::parse(text).at("overrides"));
	BOOST_TEST(!migrated.contains("children"));
}

BOOST_AUTO_TEST_CASE(NestedInstance_MissingBasePrefabStillAppliesOverrides)
{
	auto inst = parse(R"({"components":{"prefab_desc":{"__type":"prefab_desc","__parent":"memory://t/does_not_exist.desc"},
		"stat":{"__type":"stat_desc","hp":7}}})");
	entt::registry reg;
	auto e = reg.create();
	BOOST_CHECK_NO_THROW(assemble_prefab_node(*assembler, reg, e, inst.get_root()));
	BOOST_TEST(reg.get<test_util::stat_component>(e).hp == 7);
}

// ---------------------------------------------------------------- hot reload of prefab instances

BOOST_AUTO_TEST_CASE(HotReload_UpdatesLiveChildrenInPlaceAddsNewAndRemovesDropped)
{
	auto tag = put("base.prefab.desc", BASE_PREFAB);
	auto prefab = load<scn::prefab_desc>(tag);
	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *prefab, "r", tag);

	auto arm = child_named(reg, root, "arm");
	auto leg = child_named(reg, root, "leg");
	BOOST_REQUIRE(reg.valid(arm) && reg.valid(leg));

	put("base.prefab.desc", R"({"__type":"prefab_desc","__version":2,
		"transform": { "position": [1, 2, 3] },
		"components": { "stat": { "__type": "stat_desc", "hp": 11, "label": "v2" } },
		"children": [
			{ "__id": "00000000000000a1", "name": "arm", "transform": { "position": [9, 0, 0] },
			  "components": { "stat": { "__type": "stat_desc", "hp": 33 } } },
			{ "__id": "00000000000000a4", "name": "head", "components": { "stat": { "__type": "stat_desc", "hp": 5 } } },
			{ "__id": "00000000000000a3", "name": "Light", "components": { "Light": { "__type": "directional_light_desc" } } }
		]
	})");
	rs->signal_changed(tag);
	pump();
	auto changed = require_loaded<desc::desc_base>(tag);
	BOOST_REQUIRE(changed.get_sync());

	scn::trigger_hot_reload(*assembler, reg, changed);

	// same entity kept for a child that still exists, with new data
	BOOST_TEST((child_named(reg, root, "arm") == arm));
	BOOST_TEST((translation_of(reg, arm) == glm::vec3{ 9, 0, 0 }));
	BOOST_TEST(reg.get<test_util::stat_component>(arm).hp == 33);
	// root component re-applied
	BOOST_TEST(reg.get<test_util::stat_component>(root).hp == 11);
	BOOST_TEST(reg.get<test_util::stat_component>(root).label == "v2");
	// dropped child destroyed and unlinked, new child created
	BOOST_TEST(!reg.valid(leg));
	auto head = child_named(reg, root, "head");
	BOOST_REQUIRE(reg.valid(head));
	BOOST_TEST(reg.get<test_util::stat_component>(head).hp == 5);
	auto names = child_names(reg, root);
	std::ranges::sort(names);
	BOOST_TEST((names == std::vector<std::string>{ "Light", "arm", "head" }));
}

// Game code may destroy a prefab child with a bare reg.destroy; its parent still lists it (#543).
BOOST_AUTO_TEST_CASE(HotReload_ChildDestroyedByGameCodeIsDroppedFromTheList)
{
	auto tag = put("base.prefab.desc", BASE_PREFAB);
	auto prefab = load<scn::prefab_desc>(tag);
	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *prefab, "r", tag);
	auto arm = child_named(reg, root, "arm");
	auto leg = child_named(reg, root, "leg");
	BOOST_REQUIRE(reg.valid(arm) && reg.valid(leg));
	const auto listed_before = reg.get<scn::children_component>(root).children.size();

	reg.destroy(leg);
	rs->signal_changed(tag);
	pump();
	scn::trigger_hot_reload(*assembler, reg, require_loaded<desc::desc_base>(tag));

	const auto& children = reg.get<scn::children_component>(root).children;
	BOOST_TEST(std::ranges::all_of(children, [&](entt::entity e) { return reg.valid(e); }));
	BOOST_TEST((std::ranges::find(children, leg) == children.end()));
	BOOST_TEST((child_named(reg, root, "arm") == arm)); // the live child is matched as before
	BOOST_TEST(children.size() == listed_before);       // the reload re-creates "leg" from the desc
}

BOOST_AUTO_TEST_CASE(HotReload_RenamedChildIsRecreatedNotMoved_CurrentBehavior)
{
	// Children are matched by NAME only; a rename is seen as "removed + added", so the live entity
	// (and anything attached to it at runtime) is lost.
	auto tag = put("base.prefab.desc", R"({"__type":"prefab_desc","children":{"arm":{"components":{"stat":{"__type":"stat_desc","hp":3}}}}})");
	auto prefab = load<scn::prefab_desc>(tag);
	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *prefab, "r", tag);
	auto arm = child_named(reg, root, "arm");
	reg.emplace<int>(arm, 1234); // runtime-only data

	put("base.prefab.desc", R"({"__type":"prefab_desc","children":{"forearm":{"components":{"stat":{"__type":"stat_desc","hp":3}}}}})");
	rs->signal_changed(tag);
	pump();
	scn::trigger_hot_reload(*assembler, reg, require_loaded<desc::desc_base>(tag));

	BOOST_TEST(!reg.valid(arm));
	auto forearm = child_named(reg, root, "forearm");
	BOOST_REQUIRE(reg.valid(forearm));
	BOOST_TEST(!reg.all_of<int>(forearm));
}

BOOST_AUTO_TEST_CASE(HotReload_ChildKeepsItsEntityWhenRenamedButKeepsItsId)
{
	auto tag = put("base.prefab.desc", R"({"__type":"prefab_desc","__version":2,"children":[
		{"__id":"00000000000000a1","name":"arm","components":{"stat":{"__type":"stat_desc","hp":3}}}]})");
	auto prefab = load<scn::prefab_desc>(tag);
	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *prefab, "r", tag);
	auto arm = child_named(reg, root, "arm");
	reg.emplace<int>(arm, 1234); // runtime-only data

	put("base.prefab.desc", R"({"__type":"prefab_desc","__version":2,"children":[
		{"__id":"00000000000000a1","name":"forearm","components":{"stat":{"__type":"stat_desc","hp":8}}}]})");
	rs->signal_changed(tag);
	pump();
	scn::trigger_hot_reload(*assembler, reg, require_loaded<desc::desc_base>(tag));

	BOOST_TEST((child_named(reg, root, "forearm") == arm));
	BOOST_TEST(!reg.valid(child_named(reg, root, "arm")));
	BOOST_TEST(reg.get<int>(arm) == 1234);
	BOOST_TEST(reg.get<test_util::stat_component>(arm).hp == 8);
	BOOST_TEST(reg.get<scn::node_id_component>(arm).path == std::vector<uint64_t>{ 0xa1 });
}

BOOST_AUTO_TEST_CASE(HotReload_SameNamedSiblingsAreMatchedByIdNotByName)
{
	auto tag = put("base.prefab.desc", R"({"__type":"prefab_desc","__version":2,"children":[
		{"__id":"00000000000000a1","name":"x","components":{"stat":{"__type":"stat_desc","hp":1}}},
		{"__id":"00000000000000a2","name":"x","components":{"stat":{"__type":"stat_desc","hp":2}}}]})");
	auto prefab = load<scn::prefab_desc>(tag);
	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *prefab, "r", tag);
	const auto before = reg.get<scn::children_component>(root).children;
	BOOST_REQUIRE(before.size() == 2u);

	// the second node comes first and only the first one's hp changes
	put("base.prefab.desc", R"({"__type":"prefab_desc","__version":2,"children":[
		{"__id":"00000000000000a2","name":"x","components":{"stat":{"__type":"stat_desc","hp":2}}},
		{"__id":"00000000000000a1","name":"x","components":{"stat":{"__type":"stat_desc","hp":10}}}]})");
	rs->signal_changed(tag);
	pump();
	scn::trigger_hot_reload(*assembler, reg, require_loaded<desc::desc_base>(tag));

	const auto after = reg.get<scn::children_component>(root).children;
	BOOST_REQUIRE(after.size() == 2u);
	BOOST_TEST((after == before)); // both entities survived, in their original order
	BOOST_TEST(reg.get<test_util::stat_component>(before[0]).hp == 10);
	BOOST_TEST(reg.get<test_util::stat_component>(before[1]).hp == 2);
}

BOOST_AUTO_TEST_CASE(HotReload_SameNameWithAnotherIdIsANewNode)
{
	auto tag = put("base.prefab.desc", R"({"__type":"prefab_desc","__version":2,"children":[
		{"__id":"00000000000000a1","name":"arm"}]})");
	auto prefab = load<scn::prefab_desc>(tag);
	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *prefab, "r", tag);
	auto arm = child_named(reg, root, "arm");

	put("base.prefab.desc", R"({"__type":"prefab_desc","__version":2,"children":[
		{"__id":"00000000000000b1","name":"arm"}]})");
	rs->signal_changed(tag);
	pump();
	scn::trigger_hot_reload(*assembler, reg, require_loaded<desc::desc_base>(tag));

	BOOST_TEST(!reg.valid(arm));
	BOOST_REQUIRE(reg.valid(child_named(reg, root, "arm")));
}

BOOST_AUTO_TEST_CASE(NestedInstance_RecordWithAnotherIdIsAnAdditionEvenWithTheSameName)
{
	put("base.prefab.desc", BASE_PREFAB);
	auto inst = parse(R"({"__type":"prefab_desc","__version":2,
		"components":{"prefab_desc":{"__type":"prefab_desc","__parent":"memory://t/base.prefab.desc"}},
		"children":[{"__id":"00000000000000f1","name":"arm","components":{"stat":{"__type":"stat_desc","hp":77}}}]})");
	entt::registry reg;
	auto e = reg.create();
	assemble_prefab_node(*assembler, reg, e, inst.get_root());

	BOOST_TEST((child_names(reg, e) == std::vector<std::string>{ "arm", "leg", "Light", "arm" }));
	const auto& children = reg.get<scn::children_component>(e).children;
	BOOST_TEST(reg.get<test_util::stat_component>(children[0]).hp == 3);   // the base's arm, untouched
	BOOST_TEST(reg.get<test_util::stat_component>(children[3]).hp == 77);  // the addition
}

BOOST_AUTO_TEST_CASE(AssemblePrefab_FillsNodeIndexWithDistinctPathsForSameNamedSiblings)
{
	auto tag = put("base.prefab.desc", R"({"__type":"prefab_desc","__version":2,"children":[
		{"__id":"00000000000000a1","name":"x"},{"__id":"00000000000000a2","name":"x"}]})");
	auto prefab = load<scn::prefab_desc>(tag);
	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *prefab, "r", tag);

	const auto& index = scn::node_index::get(reg);
	const auto first = index.find(std::vector<uint64_t>{ 0xa1 });
	const auto second = index.find(std::vector<uint64_t>{ 0xa2 });
	BOOST_REQUIRE((first != entt::null && second != entt::null));
	BOOST_TEST((first != second));
}

BOOST_AUTO_TEST_CASE(HotReload_ReplacesChildrenEvenWhenNewVersionKeepsOnlyRenamedOnes)
{
	auto tag = put("base.prefab.desc", R"({"__type":"prefab_desc","children":{"a":{"components":{"stat":{"__type":"stat_desc"}}},"b":{"components":{"stat":{"__type":"stat_desc"}}}}})");
	auto prefab = load<scn::prefab_desc>(tag);
	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *prefab, "r", tag);

	put("base.prefab.desc", R"({"__type":"prefab_desc","children":{"b":{"components":{"stat":{"__type":"stat_desc"}}},"c":{"components":{"stat":{"__type":"stat_desc"}}}}})");
	rs->signal_changed(tag);
	pump();
	scn::trigger_hot_reload(*assembler, reg, require_loaded<desc::desc_base>(tag));

	auto names = child_names(reg, root);
	std::ranges::sort(names);
	BOOST_TEST((names == std::vector<std::string>{ "b", "c" }));
}

BOOST_AUTO_TEST_CASE(HotReload_RemovingAllChildrenDestroysLiveChildren)
{
	auto tag = put("base.prefab.desc", R"({"__type":"prefab_desc","children":{"arm":{"components":{"stat":{"__type":"stat_desc","hp":3}}}}})");
	auto prefab = load<scn::prefab_desc>(tag);
	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *prefab, "r", tag);
	auto arm = child_named(reg, root, "arm");

	put("base.prefab.desc", R"({"__type":"prefab_desc","components":{"stat":{"__type":"stat_desc","hp":1}}})");
	rs->signal_changed(tag);
	pump();
	scn::trigger_hot_reload(*assembler, reg, require_loaded<desc::desc_base>(tag));

	BOOST_TEST(!reg.valid(arm));
}

BOOST_AUTO_TEST_CASE(HotReload_OnlyReloadsInstancesOfTheChangedPrefab)
{
	auto tag_a = put("a.prefab.desc", R"({"__type":"prefab_desc","components":{"stat":{"__type":"stat_desc","hp":1}}})");
	auto tag_b = put("b.prefab.desc", R"({"__type":"prefab_desc","components":{"stat":{"__type":"stat_desc","hp":1}}})");
	entt::registry reg;
	auto ea = reg.create();
	auto eb = reg.create();
	scn::assemble_prefab(*assembler, reg, ea, *load<scn::prefab_desc>(tag_a), "a", tag_a);
	scn::assemble_prefab(*assembler, reg, eb, *load<scn::prefab_desc>(tag_b), "b", tag_b);

	put("a.prefab.desc", R"({"__type":"prefab_desc","components":{"stat":{"__type":"stat_desc","hp":2}}})");
	rs->signal_changed(tag_a);
	pump();
	scn::trigger_hot_reload(*assembler, reg, require_loaded<desc::desc_base>(tag_a));

	BOOST_TEST(reg.get<test_util::stat_component>(ea).hp == 2);
	BOOST_TEST(reg.get<test_util::stat_component>(eb).hp == 1);
}

BOOST_AUTO_TEST_CASE(HotReload_NestedInstanceSeesChangedBasePrefab)
{
	auto base_tag = put("base.prefab.desc", BASE_PREFAB);
	auto inst = load<scn::prefab_desc>(put("inst.prefab.desc", INSTANCE_PREFAB));
	entt::registry reg;
	auto e = reg.create();
	assemble_prefab_node(*assembler, reg, e, inst->get_root());
	BOOST_REQUIRE(reg.get<test_util::stat_component>(child_named(reg, e, "leg")).hp == 4);

	put("base.prefab.desc", R"({"__type":"prefab_desc","__version":2,"children":[
		{"__id":"00000000000000a2","name":"leg","components":{"stat":{"__type":"stat_desc","hp":44}}}]})");
	rs->signal_changed(base_tag);
	pump();
	scn::trigger_hot_reload(*assembler, reg, require_loaded<desc::desc_base>(base_tag));

	BOOST_TEST(reg.get<test_util::stat_component>(child_named(reg, e, "leg")).hp == 44);
}

// Nested assembly resolves its parent through the assembler's injected resource system.
BOOST_AUTO_TEST_CASE(NestedInstance_AssemblesViaInjectedResourceSystem)
{
	put("base.prefab.desc", BASE_PREFAB);
	auto inst = load<scn::prefab_desc>(put("inst.prefab.desc", INSTANCE_PREFAB));
	BOOST_REQUIRE(inst);

	entt::registry reg;
	auto e = reg.create();
	assemble_prefab_node(*assembler, reg, e, inst->get_root());

	BOOST_TEST(reg.get<test_util::stat_component>(child_named(reg, e, "leg")).hp == 4); // from the parent
	BOOST_TEST(reg.get<test_util::stat_component>(e).hp == 99);                         // local override
}

// #82: a node that only references an asset (e.g. a .glb) must keep its own transform at spawn,
// otherwise the editor syncs the identity back into the desc and Save loses the transform.
BOOST_AUTO_TEST_CASE(AssemblePrefab_NodeReferencingAssetKeepsItsOwnTransform)
{
	put("asset.prefab.desc", R"({"__type":"prefab_desc","__version":3,"components":{"stat":{"__type":"stat_desc","hp":2}}})");
	auto world_tag = put("w.desc", R"({"__type":"world_desc","__version":3,"name":"w","systems":[],"children":[
		{"__id":"00000000000000b1","name":"scene","transform":{"position":[0,-1,-6],"scale":[0.1,0.1,0.1]},
			"components":{"scene":"memory://t/asset.prefab.desc"}},
		{"__id":"00000000000000b2","name":"plain","components":{"plain":"memory://t/asset.prefab.desc"}}]})");
	auto world = load<scn::world_desc>(world_tag);
	BOOST_REQUIRE(world);

	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *world, "w", world_tag);

	auto scene = child_named(reg, root, "scene");
	BOOST_REQUIRE(scene != entt::null);
	BOOST_TEST((translation_of(reg, scene) == glm::vec3{ 0, -1, -6 }));
	BOOST_TEST(scale_x_of(reg, scene) == 0.1f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(reg.get<test_util::stat_component>(scene).hp == 2); // the referenced content is still assembled
}

// #172: the node's name stays when its reference component has another key.
BOOST_AUTO_TEST_CASE(AssemblePrefab_NodeNameSurvivesADifferentReferenceKey)
{
	put("asset.prefab.desc", R"({"__type":"prefab_desc","__version":3,"components":{"stat":{"__type":"stat_desc","hp":2}}})");
	auto world_tag = put("w.desc", R"({"__type":"world_desc","__version":3,"name":"w","systems":[],"children":[
		{"__id":"00000000000000b1","name":"robot","components":{"model_key":"memory://t/asset.prefab.desc"}}]})");
	auto world = load<scn::world_desc>(world_tag);
	BOOST_REQUIRE(world);

	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *world, "w", world_tag);

	BOOST_TEST((child_named(reg, root, "model_key") == entt::null));
	auto robot = child_named(reg, root, "robot");
	BOOST_REQUIRE(robot != entt::null);
	BOOST_TEST(reg.get<test_util::stat_component>(robot).hp == 2);
}

// ---------------------------------------------------------------- JSON kept in the default resource (#827)

namespace {

// Long enough to leave Boost.JSON's small-string buffer: the text itself lives in the value's resource.
constexpr const char* ARENA_LABEL = "a label long enough to be allocated in the arena";

bool in_default_resource(const json::value& value)
{
	return value.storage().get() == json::storage_ptr().get();
}

bool all_in_default_resource(const scn::prefab_desc::prefab_node& node)
{
	for (const auto& [key, component] : node.components) {
		if (component.overrides.storage().get() != json::storage_ptr().get()) return false;
		for (const auto& edit : component.edits) {
			if (!in_default_resource(edit.value)) return false;
		}
	}
	for (const auto& record : node.overrides) {
		if (!in_default_resource(record.value)) return false;
	}
	return std::ranges::all_of(node.children, [](const auto& child) { return all_in_default_resource(child); });
}

}

// A module or the editor hands reconcile/expand_instance a node whose records live in its own resource; what the engine
// keeps (the prefab_instance) and gives back (the expanded node) must outlive that resource.
BOOST_AUTO_TEST_CASE(NodeFromACaller_IsKeptAndExpandedInTheDefaultResource)
{
	put("base.prefab.desc", BASE_PREFAB);
	auto inst = load<scn::prefab_desc>(put("inst.prefab.desc", instance_with("")));
	BOOST_REQUIRE(inst);

	entt::registry reg;
	const auto e = reg.create();
	scn::prefab_desc::prefab_node expanded;
	res::tag source;
	{
		json::monotonic_resource arena;
		scn::prefab_desc::prefab_node node = inst->get_root();
		node.overrides.push_back(scn::override_record{ {}, "stat", "/label", json::value(ARENA_LABEL, json::storage_ptr(&arena)), scn::override_op::set });
		node.overrides.push_back(scn::override_record{ {}, "stat", "", json::parse(R"({ "hp": 41 })", json::storage_ptr(&arena)), scn::override_op::set });
		scn::reconcile(*assembler, reg, e, node, scn::reconcile_mode::spawn);
		BOOST_REQUIRE(scn::expand_instance(*assembler, node, expanded, source));
	}

	const auto& kept = reg.get<scn::prefab_instance>(e).local_overrides;
	BOOST_REQUIRE(kept.overrides.size() == 2u);
	BOOST_TEST(all_in_default_resource(kept));
	BOOST_TEST(kept.overrides[0].value.as_string() == ARENA_LABEL);
	BOOST_TEST(kept.overrides[1].value.at("hp").as_int64() == 41);

	BOOST_TEST(all_in_default_resource(expanded));
	BOOST_REQUIRE(expanded.components.contains("stat"));
	BOOST_TEST(!expanded.components.at("stat").edits.empty());
	const auto stat = scn::compose_component_json(expanded.components.at("stat"), nullptr); // the base's stat has no __parent
	BOOST_TEST(stat.at("label").as_string() == ARENA_LABEL);
	BOOST_TEST(stat.at("hp").as_int64() == 41);

	BOOST_TEST(reg.get<test_util::stat_component>(e).label == ARENA_LABEL);
	BOOST_TEST(reg.get<test_util::stat_component>(e).hp == 41);
}

// ---------------------------------------------------------------- prefabs that instantiate themselves (#924)

namespace {

// A prefab whose children instantiate prefabs: `children` is the text between the brackets of "children".
std::string prefab_with_children(std::string_view children)
{
	return std::string(R"({"__type":"prefab_desc","__version":5,"children":[)") + std::string(children) + "]}";
}

std::string instance_child(std::string_view name, std::string_view prefab_file)
{
	return std::string(R"({"name":")") + std::string(name) + R"(","components":{"ref":"memory://t/)" + std::string(prefab_file) + R"("}})";
}

std::size_t spawned_nodes(entt::registry& reg)
{
	return reg.view<scn::parent_component>().size();
}

// The spawn limits of a project while it lives.
class spawn_limits_scope
{
public:
	explicit spawn_limits_scope(const scn::spawn_limits& limits) : m_previous(scn::set_spawn_limits(limits)) {}
	~spawn_limits_scope() { scn::set_spawn_limits(m_previous); }
	spawn_limits_scope(const spawn_limits_scope&) = delete;
	spawn_limits_scope& operator=(const spawn_limits_scope&) = delete;

private:
	scn::spawn_limits m_previous;
};

scn::spawn_limits with_node_budget(std::size_t nodes)
{
	scn::spawn_limits limits;
	limits.nodes_per_spawn = nodes;
	return limits;
}

// Lowers the node budget of one spawn while it lives: the real one takes too long to reach under a sanitizer.
class node_budget : public spawn_limits_scope
{
public:
	explicit node_budget(std::size_t nodes) : spawn_limits_scope(with_node_budget(nodes)) {}
};

}

BOOST_AUTO_TEST_CASE(APrefabWhoseChildInstantiatesIt_IsBuiltOnce_AndTheSpawnEnds)
{
	const auto tag = put("self.prefab.desc", prefab_with_children(instance_child("again", "self.prefab.desc")));
	auto self = load<scn::prefab_desc>(tag);
	BOOST_REQUIRE(self);

	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *self, "self", tag);

	BOOST_TEST((child_names(reg, root) == std::vector<std::string>{ "again" }));
	const auto again = child_named(reg, root, "again");
	BOOST_REQUIRE(reg.valid(again));
	BOOST_TEST(child_names(reg, again).empty());
	BOOST_TEST(spawned_nodes(reg) == 1u);
	BOOST_TEST(!reg.all_of<scn::prefab_instance>(again));

	// The reference to itself was refused when the file was read (#952): the node holds no handle to its own prefab, so
	// nothing keeps the desc alive once its users let go, and built from its root node alone it is the same one child.
	const auto& own_reference = self->get_root().children.at(0).components.at("ref").parent_desc;
	BOOST_TEST(own_reference.has_error());
	BOOST_TEST(!own_reference.get_tag().is_valid());
	entt::registry bare;
	auto from_node = bare.create();
	assemble_prefab_node(*assembler, bare, from_node, self->get_root());
	const auto outer = child_named(bare, from_node, "again");
	BOOST_REQUIRE(bare.valid(outer));
	BOOST_TEST(child_names(bare, outer).empty());
	BOOST_TEST(spawned_nodes(bare) == 1u);
}

BOOST_AUTO_TEST_CASE(PrefabsThatInstantiateEachOther_EndWhereTheCircleCloses)
{
	const auto first_tag = put("first.prefab.desc", prefab_with_children(instance_child("to_second", "second.prefab.desc")));
	const auto second_tag = put("second.prefab.desc", prefab_with_children(instance_child("to_first", "first.prefab.desc")));
	auto first = load<scn::prefab_desc>(first_tag);
	auto second = load<scn::prefab_desc>(second_tag);
	BOOST_REQUIRE(first);
	BOOST_REQUIRE(second);

	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *first, "first", first_tag);

	const auto to_second = child_named(reg, root, "to_second");
	BOOST_REQUIRE(reg.valid(to_second));
	BOOST_TEST(reg.get<scn::prefab_instance>(to_second).source_prefab == second_tag);
	const auto to_first = child_named(reg, to_second, "to_first");
	BOOST_REQUIRE(reg.valid(to_first));
	BOOST_TEST(child_names(reg, to_first).empty());
	BOOST_TEST(spawned_nodes(reg) == 2u);
}

// Only one component of a node makes it an instance; another one whose parent is a prefab is spawned through the
// assembler, which must know the same spawn is still running.
BOOST_AUTO_TEST_CASE(APrefabReachedAgainThroughASecondComponent_IsNotBuiltAgain)
{
	put("leaf.prefab.desc", prefab_with_children(R"({"name":"tip"})"));
	const auto tag = put("twice.prefab.desc", prefab_with_children(
		R"({"name":"both","components":{"a_first":"memory://t/leaf.prefab.desc","b_second":"memory://t/twice.prefab.desc"}})"));
	auto twice = load<scn::prefab_desc>(tag);
	BOOST_REQUIRE(twice);

	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *twice, "twice", tag);

	const auto both = child_named(reg, root, "both");
	BOOST_REQUIRE(reg.valid(both));
	BOOST_TEST((child_names(reg, both) == std::vector<std::string>{ "tip" }));
	BOOST_TEST(spawned_nodes(reg) == 2u);
}

BOOST_AUTO_TEST_CASE(OnePrefabUnderTwoSiblings_IsNoCircle)
{
	put("leaf.prefab.desc", prefab_with_children(R"({"name":"tip"})"));
	const auto tag = put("pair.prefab.desc", prefab_with_children(
		instance_child("left", "leaf.prefab.desc") + "," + instance_child("right", "leaf.prefab.desc")));
	auto pair = load<scn::prefab_desc>(tag);
	BOOST_REQUIRE(pair);

	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *pair, "pair", tag);

	for (const char* side : { "left", "right" }) {
		BOOST_TEST_CONTEXT(side) {
			const auto child = child_named(reg, root, side);
			BOOST_REQUIRE(reg.valid(child));
			BOOST_TEST((child_names(reg, child) == std::vector<std::string>{ "tip" }));
		}
	}
}

// Ten children that each instantiate the next prefab, three prefabs deep, ask for 1110 nodes from three small files.
BOOST_AUTO_TEST_CASE(AFanOfInstances_IsCutAtTheNodeBudgetOfOneSpawn)
{
	constexpr int k_levels = 3;
	constexpr int k_width = 10;
	constexpr std::size_t k_budget = 500;
	const node_budget budget(k_budget);
	put("fan4.prefab.desc", prefab_with_children(""));
	for (int level = k_levels; level >= 1; --level) {
		std::string children;
		for (int i = 0; i < k_width; ++i) {
			if (i > 0) children += ",";
			children += instance_child("c" + std::to_string(i), "fan" + std::to_string(level + 1) + ".prefab.desc");
		}
		put("fan" + std::to_string(level) + ".prefab.desc", prefab_with_children(children));
	}
	const auto tag = tag_of("fan1.prefab.desc");
	auto fan = load<scn::prefab_desc>(tag);
	BOOST_REQUIRE(fan);

	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *fan, "fan", tag);

	BOOST_TEST(spawned_nodes(reg) < k_budget);
	BOOST_TEST(spawned_nodes(reg) > k_budget / 2);
	// What was built before the cut is whole: the first branch goes all the way down.
	entt::entity at = root;
	for (int level = 1; level <= k_levels; ++level) {
		at = child_named(reg, at, "c0");
		BOOST_REQUIRE(reg.valid(at));
	}
}

// ---------------------------------------------------------------- what a prefab is open for (#924)

// The node an outer file hangs below an instance is that file's content, not the prefab's: it may instantiate it too.
BOOST_AUTO_TEST_CASE(AnInstanceBelowAnInstanceOfTheSamePrefab_IsNoCircle)
{
	const auto leaf_tag = put("leaf.prefab.desc", prefab_with_children(R"({"name":"tip"})"));
	const auto tag = put("stack.prefab.desc", prefab_with_children(
		R"({"name":"n","components":{"ref":"memory://t/leaf.prefab.desc"},"children":[)" + instance_child("m", "leaf.prefab.desc") + "]}"));
	auto stack = load<scn::prefab_desc>(tag);
	BOOST_REQUIRE(stack);

	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *stack, "stack", tag);

	const auto n = child_named(reg, root, "n");
	BOOST_REQUIRE(reg.valid(n));
	BOOST_TEST((child_names(reg, n) == std::vector<std::string>{ "tip", "m" }));
	BOOST_TEST(reg.get<scn::prefab_instance>(n).source_prefab == leaf_tag);
	const auto m = child_named(reg, n, "m");
	BOOST_REQUIRE(reg.valid(m));
	BOOST_TEST((child_names(reg, m) == std::vector<std::string>{ "tip" }));
	BOOST_REQUIRE(reg.all_of<scn::prefab_instance>(m));
	BOOST_TEST(reg.get<scn::prefab_instance>(m).source_prefab == leaf_tag);
	BOOST_TEST(spawned_nodes(reg) == 4u);
}

BOOST_AUTO_TEST_CASE(ANodeARecordAddsBelowAnInstance_MayInstantiateTheSamePrefab)
{
	const auto leaf_tag = put("leaf.prefab.desc", prefab_with_children(R"({"name":"tip"})"));
	const auto tag = put("grown.prefab.desc", prefab_with_children(
		R"({"name":"n","components":{"ref":"memory://t/leaf.prefab.desc"},"overrides":[{"target":[],"op":"add_node","value":)"
		R"({"__id":"00000000000000e1","name":"added","components":{"ref":"memory://t/leaf.prefab.desc"}}}]})"));
	auto grown = load<scn::prefab_desc>(tag);
	BOOST_REQUIRE(grown);

	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *grown, "grown", tag);

	const auto n = child_named(reg, root, "n");
	BOOST_REQUIRE(reg.valid(n));
	BOOST_TEST((child_names(reg, n) == std::vector<std::string>{ "tip", "added" }));
	const auto added = child_named(reg, n, "added");
	BOOST_REQUIRE(reg.valid(added));
	BOOST_TEST((child_names(reg, added) == std::vector<std::string>{ "tip" }));
	BOOST_REQUIRE(reg.all_of<scn::prefab_instance>(added));
	BOOST_TEST(reg.get<scn::prefab_instance>(added).source_prefab == leaf_tag);
}

// The node an outer file hangs below an instance is still inside that outer file: its reference to the file itself is
// refused when the file is read (#952), so the node expands nothing.
BOOST_AUTO_TEST_CASE(ANodeBelowAnInstance_ThatInstantiatesItsOwnFile_IsRefused)
{
	put("leaf.prefab.desc", prefab_with_children(R"({"name":"tip"})"));
	const auto tag = put("stack.prefab.desc", prefab_with_children(
		R"({"name":"n","components":{"ref":"memory://t/leaf.prefab.desc"},"children":[)" + instance_child("m", "stack.prefab.desc") + "]}"));
	auto stack = load<scn::prefab_desc>(tag);
	BOOST_REQUIRE(stack);

	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *stack, "stack", tag);

	const auto m = child_named(reg, child_named(reg, root, "n"), "m");
	BOOST_REQUIRE(reg.valid(m));
	BOOST_TEST(child_names(reg, m).empty());
	BOOST_TEST(!reg.all_of<scn::prefab_instance>(m));
	BOOST_TEST(spawned_nodes(reg) == 3u);
}

// A world, or a prefab spawned as such, is not a level of nesting: sixteen prefabs open one inside another below it.
BOOST_AUTO_TEST_CASE(SixteenPrefabsNestBelowTheFileASpawnStartsFrom_TheNextOneIsRefused)
{
	const int k_last = static_cast<int>(scn::spawn_limits{}.nesting_depth) + 1;
	put("deep" + std::to_string(k_last) + ".prefab.desc", prefab_with_children(R"({"name":"end"})"));
	for (int level = k_last - 1; level >= 0; --level) {
		put("deep" + std::to_string(level) + ".prefab.desc",
			prefab_with_children(instance_child("next", "deep" + std::to_string(level + 1) + ".prefab.desc")));
	}
	const auto tag = tag_of("deep0.prefab.desc");
	auto deep = load<scn::prefab_desc>(tag);
	BOOST_REQUIRE(deep);

	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *deep, "deep", tag);

	entt::entity at = root;
	for (int level = 1; level < k_last; ++level) {
		BOOST_TEST_CONTEXT("level " << level) {
			at = child_named(reg, at, "next");
			BOOST_REQUIRE(reg.valid(at));
			BOOST_REQUIRE(reg.all_of<scn::prefab_instance>(at));
			BOOST_TEST(reg.get<scn::prefab_instance>(at).source_prefab == tag_of("deep" + std::to_string(level) + ".prefab.desc"));
		}
	}
	const auto refused = child_named(reg, at, "next");
	BOOST_REQUIRE(reg.valid(refused));
	BOOST_TEST(!reg.all_of<scn::prefab_instance>(refused));
	BOOST_TEST(child_names(reg, refused).empty());
}

// ---------------------------------------------------------------- hot reload of a circle and of a fan (#924)

// The changed prefab is open while its live instance is rebuilt, as it is while it is spawned.
BOOST_AUTO_TEST_CASE(HotReload_ACircleBackToTheReloadedPrefab_IsRefused_AndTheLiveNodeIsNoInstanceAnyMore)
{
	const auto leaf_tag = put("leaf.prefab.desc", prefab_with_children(R"({"name":"tip"})"));
	const auto back_tag = put("back.prefab.desc", prefab_with_children(instance_child("again", "leaf.prefab.desc")));
	const auto tag = put("loop.prefab.desc", prefab_with_children(instance_child("kid", "back.prefab.desc")));
	auto loop = load<scn::prefab_desc>(tag);
	BOOST_REQUIRE(loop);

	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *loop, "loop", tag);

	const auto kid = child_named(reg, root, "kid");
	BOOST_REQUIRE(reg.valid(kid));
	const auto again = child_named(reg, kid, "again");
	BOOST_REQUIRE(reg.valid(again));
	BOOST_REQUIRE(reg.all_of<scn::prefab_instance>(again));
	BOOST_TEST(reg.get<scn::prefab_instance>(again).source_prefab == leaf_tag);
	BOOST_TEST(spawned_nodes(reg) == 3u);

	put("back.prefab.desc", prefab_with_children(instance_child("again", "loop.prefab.desc")));
	rs->signal_changed(back_tag);
	pump();
	scn::trigger_hot_reload(*assembler, reg, require_loaded<desc::desc_base>(tag));

	BOOST_TEST((child_named(reg, root, "kid") == kid));
	BOOST_TEST(reg.get<scn::prefab_instance>(kid).source_prefab == back_tag);
	BOOST_TEST((child_named(reg, kid, "again") == again));
	BOOST_TEST(child_names(reg, again).empty());
	BOOST_TEST(!reg.all_of<scn::prefab_instance>(again));
	BOOST_TEST(spawned_nodes(reg) == 2u);
}

BOOST_AUTO_TEST_CASE(HotReload_CutAtTheNodeBudget_KeepsTheLiveChildrenItDidNotReach)
{
	constexpr int k_width = 6;
	std::string children;
	for (int i = 0; i < k_width; ++i) {
		if (i > 0) children += ",";
		children += R"({"name":"c)" + std::to_string(i) + R"("})";
	}
	const auto tag = put("wide.prefab.desc", prefab_with_children(children));
	auto wide = load<scn::prefab_desc>(tag);
	BOOST_REQUIRE(wide);

	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *wide, "wide", tag);
	const auto before = reg.get<scn::children_component>(root).children;
	BOOST_REQUIRE(before.size() == static_cast<std::size_t>(k_width));

	const node_budget budget(3);
	scn::trigger_hot_reload(*assembler, reg, require_loaded<desc::desc_base>(tag));

	BOOST_TEST((reg.get<scn::children_component>(root).children == before));
	BOOST_TEST(std::ranges::all_of(before, [&] (entt::entity e) { return reg.valid(e); }));
}

// The budget is that of one call: two live instances that each fit in it do not get one each.
BOOST_AUTO_TEST_CASE(HotReload_TwoInstancesShareOneNodeBudget_TheOneNotReachedKeepsItsLiveChildren)
{
	const auto tag = put("duo.prefab.desc", prefab_with_children(R"({"name":"old0"},{"name":"old1"})"));
	auto duo = load<scn::prefab_desc>(tag);
	BOOST_REQUIRE(duo);

	entt::registry reg;
	const entt::entity roots[] = { reg.create(), reg.create() };
	for (const auto root : roots) {
		scn::assemble_prefab(*assembler, reg, root, *duo, "duo", tag);
	}
	const std::vector<entt::entity> before[] = {
		reg.get<scn::children_component>(roots[0]).children, reg.get<scn::children_component>(roots[1]).children };

	put("duo.prefab.desc", prefab_with_children(R"({"name":"new0"},{"name":"new1"})"));
	rs->signal_changed(tag);
	pump();
	// A root and its two children: what one instance takes, and all there is for both.
	const node_budget budget(3);
	scn::trigger_hot_reload(*assembler, reg, require_loaded<desc::desc_base>(tag));

	const std::vector<std::string> rebuilt_names{ "new0", "new1" };
	std::size_t rebuilt = 0;
	std::size_t untouched = 0;
	for (std::size_t i = 0; i < 2; ++i) {
		if (child_names(reg, roots[i]) == rebuilt_names) {
			++rebuilt;
		} else {
			const bool alive = std::ranges::all_of(before[i], [&] (entt::entity e) { return reg.valid(e); });
			if (alive && reg.get<scn::children_component>(roots[i]).children == before[i]) ++untouched;
		}
	}
	BOOST_TEST(rebuilt == 1u);
	BOOST_TEST(untouched == 1u);
	BOOST_TEST(spawned_nodes(reg) == 4u);
}

// The live instance is reloaded with the file it is content of open (#993), as in a spawn: the circle closes where a
// spawn from the top closes it. What that file is inside is not open, which this circle does not need.
BOOST_AUTO_TEST_CASE(HotReload_OfAnInstanceNode_WhoseFileNowComesBackToItselfThroughASecondFile_EndsWhereASpawnDoes)
{
	put("leaf.prefab.desc", prefab_with_children(R"({"name":"tip"})"));
	const auto changed_tag = put("changed.prefab.desc", prefab_with_children(instance_child("again", "leaf.prefab.desc")));
	const auto second_tag = put("second.prefab.desc", prefab_with_children(instance_child("to_changed", "changed.prefab.desc")));
	const auto host_tag = put("host.prefab.desc", prefab_with_children(instance_child("kid", "second.prefab.desc")));
	auto host = load<scn::prefab_desc>(host_tag);
	BOOST_REQUIRE(host);

	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *host, "host", host_tag);

	const auto kid = child_named(reg, root, "kid");
	BOOST_REQUIRE(reg.valid(kid));
	const auto to_changed = child_named(reg, kid, "to_changed");
	BOOST_REQUIRE(reg.valid(to_changed));
	BOOST_REQUIRE(reg.all_of<scn::prefab_instance>(to_changed));
	BOOST_REQUIRE(reg.get<scn::prefab_instance>(to_changed).source_prefab == changed_tag);
	// An instance node, not the root of a prefab spawned as such: it remembers the node that references the prefab.
	BOOST_REQUIRE(!reg.get<scn::prefab_instance>(to_changed).local_overrides.components.empty());
	const auto again = child_named(reg, to_changed, "again");
	BOOST_REQUIRE(reg.valid(again));
	BOOST_TEST(spawned_nodes(reg) == 4u);

	put("changed.prefab.desc", prefab_with_children(instance_child("again", "second.prefab.desc")));
	rs->signal_changed(changed_tag);
	pump();
	scn::trigger_hot_reload(*assembler, reg, require_loaded<desc::desc_base>(changed_tag));

	BOOST_TEST((child_named(reg, kid, "to_changed") == to_changed));
	BOOST_TEST(reg.get<scn::prefab_instance>(to_changed).source_prefab == changed_tag);
	BOOST_TEST(reg.get<scn::prefab_instance>(to_changed).content_of == second_tag);
	BOOST_TEST((child_names(reg, to_changed) == std::vector<std::string>{ "again" }));
	// The second file is open while the reloaded node is built: the reference back to it is refused at once.
	BOOST_TEST((child_named(reg, to_changed, "again") == again));
	BOOST_TEST(!reg.all_of<scn::prefab_instance>(again));
	BOOST_TEST(child_names(reg, again).empty());
	BOOST_TEST(spawned_nodes(reg) == 3u);

	// From the top the host and the second file are open already: the circle closes at `again`.
	entt::registry fresh;
	auto fresh_root = fresh.create();
	scn::assemble_prefab(*assembler, fresh, fresh_root, *host, "host", host_tag);
	BOOST_TEST(spawned_nodes(fresh) == 3u);
}

// ---------------------------------------------------------------- a desc holds no handle to itself (#952)

namespace {

// An asset index that knows one file.
class one_file_index final : public res::asset_index
{
public:
	one_file_index(res::tag file, const res::asset_id& id) : m_file(std::move(file)), m_id(id) {}

	std::optional<res::asset_id> id_of(const res::tag& tag) const override
	{
		return tag == m_file ? std::optional{ m_id } : std::nullopt;
	}
	std::optional<res::tag> path_of(const res::asset_id& id) const override
	{
		return id == m_id ? std::optional{ m_file } : std::nullopt;
	}

private:
	res::tag m_file;
	res::asset_id m_id;
};

// A child whose typed component names its parent desc by `reference`, a JSON value.
std::string parent_child(std::string_view name, std::string_view reference)
{
	return std::string(R"({"name":")") + std::string(name) + R"(","components":{"ref":{"__type":"prefab_desc","__parent":)"
		+ std::string(reference) + "}}}";
}

// Where the load behind `handle` reported a reference of a file to itself, sorted.
std::vector<std::string> self_references(const res::res_handle<desc::desc_base>& handle)
{
	res::diagnostics_collector collector;
	handle.collect_into(collector);
	std::vector<std::string> paths;
	for (const auto& item : collector.items()) {
		if (item.kind == res::diagnostic_kind::cycle && item.reason.find("refers to itself") != std::string::npos) {
			paths.push_back(item.json_path);
		}
	}
	std::ranges::sort(paths);
	return paths;
}

bool reference_refused(const res::res_handle<desc::desc_base>& handle, std::size_t child)
{
	const auto prefab = std::dynamic_pointer_cast<scn::prefab_desc>(handle.get());
	if (!prefab || prefab->get_root().children.size() <= child) return false;
	const auto& components = prefab->get_root().children[child].components;
	const auto found = components.find("ref");
	return found != components.end() && found->second.parent_desc.has_error();
}

}

BOOST_AUTO_TEST_CASE(APrefabThatRefersToItself_ReportsACycle_AndGoesWithItsLastHandle)
{
	const auto tag = put("own.prefab.desc", prefab_with_children(instance_child("again", "own.prefab.desc")));
	std::weak_ptr<desc::desc_base> watched;
	{
		auto handle = require_loaded<desc::desc_base>(tag);
		BOOST_REQUIRE(handle.is_ready());
		watched = handle.get();
		BOOST_TEST(!watched.expired());
		BOOST_TEST(reference_refused(handle, 0));

		res::diagnostics_collector collector;
		handle.collect_into(collector);
		const auto items = collector.items();
		const auto cycle = std::ranges::find_if(items, [](const res::diagnostic& d) { return d.kind == res::diagnostic_kind::cycle; });
		BOOST_REQUIRE((cycle != items.end()));
		BOOST_TEST((cycle->severity == res::diagnostic_severity::warning));
		BOOST_TEST(cycle->resource == tag.string());
		BOOST_TEST(cycle->json_path == "/children/0/components/ref");
		BOOST_TEST(cycle->reason.find("own.prefab.desc") != std::string::npos);
		BOOST_TEST(self_references(handle).size() == 1u);
	}
	pump();
	BOOST_TEST(watched.expired());
}

namespace
{

// The cycle diagnostics of the loads behind `handles` and of all they loaded, each once.
std::vector<res::diagnostic> cycles_of(std::initializer_list<const res::res_handle<desc::desc_base>*> handles)
{
	std::vector<res::diagnostic> found;
	for (const auto* handle : handles) {
		res::diagnostics_collector collector;
		handle->collect_into(collector);
		for (const auto& item : collector.items()) {
			const bool known = std::ranges::any_of(found, [&](const res::diagnostic& seen) {
				return seen.resource == item.resource && seen.json_path == item.json_path && seen.reason == item.reason;
			});
			if (item.kind == res::diagnostic_kind::cycle && !known) found.push_back(item);
		}
	}
	return found;
}

std::string cycle_chain(const res::tag& from, const res::tag& to)
{
	return std::string(from.view()) + " -> " + std::string(to.view()) + " -> " + std::string(from.view());
}

}

// #958: each block owns its desc and each desc a handle to the next block, so two files that refer to each other would
// keep each other loaded for good. The reference that closes the cycle is refused; which one depends on which file
// loaded first, the diagnostic is there either way.
BOOST_AUTO_TEST_CASE(PrefabsThatReferToEachOther_ReportOneCycle_AndGoWithTheirLastHandles_WhicheverLoadsFirst)
{
	for (const bool first_loads_first : { true, false }) {
		const std::string first_name = std::string(first_loads_first ? "a" : "b") + "_first.prefab.desc";
		const std::string second_name = std::string(first_loads_first ? "a" : "b") + "_second.prefab.desc";
		const auto first_tag = put(first_name, prefab_with_children(instance_child("to_second", second_name)));
		const auto second_tag = put(second_name, prefab_with_children(instance_child("to_first", first_name)));

		std::weak_ptr<desc::desc_base> first_watched;
		std::weak_ptr<desc::desc_base> second_watched;
		{
			// Both are asked for before either loads: the two loads run at once.
			auto earlier = rs->require<desc::desc_base>(first_loads_first ? first_tag : second_tag);
			auto later = rs->require<desc::desc_base>(first_loads_first ? second_tag : first_tag);
			pump();
			BOOST_REQUIRE(earlier.is_ready());
			BOOST_REQUIRE(later.is_ready());
			const auto& first = first_loads_first ? earlier : later;
			const auto& second = first_loads_first ? later : earlier;
			first_watched = first.get();
			second_watched = second.get();

			const auto cycles = cycles_of({ &earlier, &later });
			BOOST_REQUIRE(cycles.size() == 1u);
			const bool second_refused = cycles[0].resource == second_tag.string();
			const res::tag& refused = second_refused ? second_tag : first_tag;
			const res::tag& target = second_refused ? first_tag : second_tag;
			BOOST_TEST(reference_refused(second_refused ? second : first, 0));
			BOOST_TEST(!reference_refused(second_refused ? first : second, 0));
			BOOST_TEST((cycles[0].severity == res::diagnostic_severity::warning));
			BOOST_TEST(cycles[0].resource == refused.string());
			BOOST_TEST(cycles[0].json_path == "/children/0/components/ref");
			BOOST_TEST(cycles[0].reason == res::reference_cycle_text(target.view(), cycle_chain(refused, target)));
		}
		pump();
		BOOST_TEST(first_watched.expired());
		BOOST_TEST(second_watched.expired());
	}
}

// From the review of #962: an inline desc has its own memory:// tag, so a reference from it to the file it is written
// in passes the check of a file against itself (#952), and holds its owner all the same.
BOOST_AUTO_TEST_CASE(AnInlineDescThatRefersToTheFileItIsWrittenIn_IsACycle_AndGoesWithItsLastHandle)
{
	// A component's '__parent' written inline is the field that loads an inline desc (its memory:// copy).
	const auto tag = put("holder.prefab.desc", prefab_with_children(parent_child("inline",
		prefab_with_children(instance_child("back", "holder.prefab.desc")))));

	std::weak_ptr<desc::desc_base> watched;
	{
		auto handle = require_loaded<desc::desc_base>(tag);
		BOOST_REQUIRE(handle.is_ready());
		watched = handle.get();
		const auto holder = std::dynamic_pointer_cast<scn::prefab_desc>(handle.get());
		BOOST_REQUIRE(holder);
		BOOST_REQUIRE(holder->get_root().children.at(0).components.at("ref").parent_desc.is_ready());

		// The inline desc is shown as the file and the pointer it is written at, not as its memory:// copy.
		const std::string written = std::string(tag.view()) + "#/children/0/components/ref/__parent";
		const auto cycles = cycles_of({ &handle });
		BOOST_REQUIRE(cycles.size() == 1u);
		BOOST_TEST(cycles[0].reason == res::reference_cycle_text(tag.view(),
			written + " -> " + std::string(tag.view()) + " -> " + written));
		BOOST_TEST(cycles[0].resource == tag.string());
		BOOST_TEST(cycles[0].json_path.starts_with("/children/0/components/ref/__parent"));
	}
	pump();
	BOOST_TEST(watched.expired());
}

BOOST_AUTO_TEST_CASE(OnceTheCycleIsTakenOutOfAFile_TheOtherOneLoadsItsReferenceAgain)
{
	const auto first_tag = put("mend_first.prefab.desc",
		prefab_with_children(instance_child("to_second", "mend_second.prefab.desc")));
	const auto second_tag = put("mend_second.prefab.desc",
		prefab_with_children(instance_child("to_first", "mend_first.prefab.desc")));
	{
		auto first = require_loaded<desc::desc_base>(first_tag);
		auto second = require_loaded<desc::desc_base>(second_tag);
		BOOST_REQUIRE(first.is_ready());
		BOOST_REQUIRE(second.is_ready());
		BOOST_TEST(reference_refused(second, 0));
	}
	pump();

	put("mend_first.prefab.desc", prefab_with_children(R"({"name":"plain"})"));
	rs->signal_changed(first_tag);
	rs->signal_changed(second_tag);
	pump();

	auto second = require_loaded<desc::desc_base>(second_tag);
	BOOST_REQUIRE(second.is_ready());
	BOOST_TEST(!reference_refused(second, 0));
	BOOST_TEST(cycles_of({ &second }).empty());
}

// The same while the old blocks are still held: their references go with the eviction, not when the file loads again,
// so the other file, reloaded first, is not refused for a cycle that is gone (#958 review).
BOOST_AUTO_TEST_CASE(OnceTheCycleIsTakenOutOfAFile_TheOtherOneReloadedFirst_LoadsItsReference_WhileTheOldOnesLive)
{
	const auto first_tag = put("live_first.prefab.desc",
		prefab_with_children(instance_child("to_second", "live_second.prefab.desc")));
	const auto second_tag = put("live_second.prefab.desc",
		prefab_with_children(instance_child("to_first", "live_first.prefab.desc")));
	auto old_first = require_loaded<desc::desc_base>(first_tag);
	auto old_second = require_loaded<desc::desc_base>(second_tag);
	BOOST_REQUIRE(old_second.is_ready());
	BOOST_TEST(reference_refused(old_second, 0));

	put("live_first.prefab.desc", prefab_with_children(R"({"name":"plain"})"));
	rs->signal_changed(first_tag);
	rs->signal_changed(second_tag);
	pump();

	// Only the second file is asked for again: the first one loads through its reference.
	auto second = require_loaded<desc::desc_base>(second_tag);
	BOOST_REQUIRE(second.is_ready());
	BOOST_TEST(second.get() != old_second.get());
	BOOST_TEST(!reference_refused(second, 0));
	BOOST_TEST(cycles_of({ &second }).empty());
}

namespace
{

std::string parent_by_guid(const res::asset_id& id, std::string_view stale_path)
{
	return std::string(R"("__parent":{"guid":")") + res::to_text(id) + R"(","path":"memory://t/)"
		+ std::string(stale_path) + R"("})";
}

}

// #964: every loader of a desc file reads its own '__parent' through desc_system::parent_of: the file that holds the
// guid now, not the path the file still has.
BOOST_AUTO_TEST_CASE(AParentWrittenByGuidWithAStalePath_IsTheFileThatHoldsTheGuid_ForAPrefabAndAWorld)
{
	const res::asset_id id{ 0x6f1c0b5200004000ull, 0x8000000000000964ull };
	const auto moved = put("moved_base.prefab.desc", prefab_with_children(R"({"name":"from_moved"})"));
	put("old_base.prefab.desc", prefab_with_children(R"({"name":"from_old"})"));
	const auto moved_world = put("moved.world.desc",
		R"({"__type":"world_desc","__version":3,"name":"moved","systems":[],"children":[]})");
	put("old.world.desc", R"({"__type":"world_desc","__version":3,"name":"old","systems":[],"children":[]})");

	rs->set_asset_index(std::make_shared<one_file_index>(moved, id));
	const auto variant = load<scn::prefab_desc>(put("by_guid_variant.prefab.desc",
		R"({"__type":"prefab_desc","__version":5,"__layer":2,)" + parent_by_guid(id, "old_base.prefab.desc") + "}"));
	BOOST_REQUIRE(variant);
	BOOST_TEST(variant->get_parent() == moved);
	BOOST_REQUIRE(variant->get_root().children.size() == 1u);
	BOOST_TEST(variant->get_root().children[0].name == "from_moved");

	rs->set_asset_index(std::make_shared<one_file_index>(moved_world, id));
	const auto world = load<scn::world_desc>(put("by_guid.world.desc",
		R"({"__type":"world_desc","__version":3,)" + parent_by_guid(id, "old.world.desc") + "}"));
	BOOST_REQUIRE(world);
	BOOST_TEST(world->get_parent() == moved_world);
	BOOST_TEST(world->get_name() == "moved");
	rs->set_asset_index(nullptr);
}

BOOST_AUTO_TEST_CASE(AParentWrittenByAGuidNoFileHolds_AndNoPath_FailsTheLoadAtTheParent)
{
	const res::asset_id held{ 0x6f1c0b5200004000ull, 0x8000000000000964ull };
	const res::asset_id unknown{ 0x6f1c0b5200004000ull, 0x8000000000000965ull };
	rs->set_asset_index(std::make_shared<one_file_index>(put("held.prefab.desc", prefab_with_children("")), held));
	const auto tag = put("unheld.prefab.desc",
		R"({"__type":"prefab_desc","__version":5,"__layer":2,"__parent":{"guid":")" + res::to_text(unknown) + R"("}})");

	auto handle = require_loaded<desc::desc_base>(tag);
	BOOST_TEST(handle.has_error());
	res::diagnostics_collector collector;
	handle.collect_into(collector);
	const auto items = collector.items();
	const auto parent = std::ranges::find_if(items, [](const res::diagnostic& d) {
		return d.json_path == "/__parent";
	});
	BOOST_REQUIRE((parent != items.end()));
	BOOST_TEST(parent->kind == std::string(res::diagnostic_kind::missing_parent));
	const std::string expected = std::format(
		"desc '{}': '__parent' names the guid {}, which no file holds, and no path", tag.view(), res::to_text(unknown));
	BOOST_TEST(parent->reason == expected);
	rs->set_asset_index(nullptr);
}

namespace
{

// What the load behind `handle` reported at "/__parent", or nothing.
template<class T>
std::optional<res::diagnostic> parent_problem(const res::res_handle<T>& handle)
{
	res::diagnostics_collector collector;
	handle.collect_into(collector);
	for (const auto& item : collector.items()) {
		if (item.json_path == "/__parent") return item;
	}
	return std::nullopt;
}

}

BOOST_AUTO_TEST_CASE(TheParentOfAFile_ItsGuidNobodyHoldsWithAPath_IsThePath_AndAWrongOneFailsAtTheParent)
{
	const res::asset_id held{ 0x6f1c0b5200004000ull, 0x8000000000000964ull };
	const res::asset_id unknown{ 0x6f1c0b5200004000ull, 0x8000000000000968ull };
	const auto base = put("pathed_base.prefab.desc", prefab_with_children(R"({"name":"from_path"})"));
	rs->set_asset_index(std::make_shared<one_file_index>(put("held_only.prefab.desc", prefab_with_children("")), held));

	const auto by_path = load<scn::prefab_desc>(put("unknown_guid.prefab.desc",
		R"({"__type":"prefab_desc","__version":5,"__layer":2,)" + parent_by_guid(unknown, "pathed_base.prefab.desc")
		+ "}"));
	BOOST_REQUIRE(by_path);
	BOOST_TEST(by_path->get_parent() == base);

	const auto refused = [this](std::string_view name, std::string_view parent, std::string_view kind,
		const std::string& why) {
		const auto tag = put(name, std::string(R"({"__type":"prefab_desc","__version":5,"__layer":2,"__parent":)")
			+ std::string(parent) + "}");
		auto handle = require_loaded<desc::desc_base>(tag);
		BOOST_TEST(handle.has_error(), name);
		const auto problem = parent_problem(handle);
		BOOST_REQUIRE_MESSAGE(problem, name);
		BOOST_TEST(problem->kind == std::string(kind), name);
		BOOST_TEST(problem->reason == std::format("desc '{}': {}", tag.view(), why), name);
	};
	refused("wrong_form.prefab.desc", "5", res::diagnostic_kind::missing_parent,
		R"(invalid '__parent': a path or a {"guid", "path"} reference is expected)");
	refused("empty_string.prefab.desc", R"("")", res::diagnostic_kind::missing_parent,
		"invalid '__parent': empty path");
	refused("empty_path.prefab.desc", R"({"path":""})", res::diagnostic_kind::missing_parent,
		"invalid '__parent': empty path");
	rs->set_asset_index(nullptr);
}

BOOST_AUTO_TEST_CASE(SelfParentByGuid_AndTwoFilesWhoseParentsAreEachOtherByGuid_AreCycles)
{
	const res::asset_id id_a{ 0x6f1c0b5200004000ull, 0x8000000000000969ull };
	const auto self_tag = tag_of("self_by_id.prefab.desc");
	rs->set_asset_index(std::make_shared<one_file_index>(self_tag, id_a));
	put("self_by_id.prefab.desc", R"({"__type":"prefab_desc","__version":5,"__layer":2,)"
		+ parent_by_guid(id_a, "nowhere.prefab.desc") + "}");
	auto self = require_loaded<desc::desc_base>(self_tag);
	BOOST_TEST(self.has_error());
	const auto own = parent_problem(self);
	BOOST_REQUIRE(own);
	BOOST_TEST(own->kind == std::string(res::diagnostic_kind::cycle));

	// A's parent is B by B's guid, B's parent is A by its path: a cycle of '__parent' links alone, the wait graph's.
	const res::asset_id id_b{ 0x6f1c0b5200004000ull, 0x800000000000096aull };
	const auto b = tag_of("pair_b.prefab.desc");
	rs->set_asset_index(std::make_shared<one_file_index>(b, id_b));
	const auto a = put("pair_a.prefab.desc", R"({"__type":"prefab_desc","__version":5,"__layer":2,)"
		+ parent_by_guid(id_b, "pair_stale.prefab.desc") + "}");
	put("pair_b.prefab.desc",
		R"({"__type":"prefab_desc","__version":5,"__layer":2,"__parent":"memory://t/pair_a.prefab.desc"})");
	auto pair = require_loaded<desc::desc_base>(a);
	BOOST_TEST(pair.has_error());
	res::diagnostics_collector collector;
	pair.collect_into(collector);
	const auto items = collector.items();
	BOOST_TEST(std::ranges::any_of(items, [](const res::diagnostic& d) {
		return d.kind == res::diagnostic_kind::cycle && d.reason.starts_with("dependency cycle: ");
	}));
	rs->set_asset_index(nullptr);
}

BOOST_AUTO_TEST_CASE(AWorldWhoseParentGuidNobodyHolds_AndNoPath_FailsAtTheParent)
{
	const res::asset_id unknown{ 0x6f1c0b5200004000ull, 0x800000000000096bull };
	const auto tag = put("unheld.world.desc",
		std::string(R"({"__type":"world_desc","__version":3,"__parent":{"guid":")") + res::to_text(unknown) + R"("}})");
	// As a world: through the world adapter, whose errors now read "desc '...'" like every desc's.
	auto handle = require_loaded<scn::world_desc>(tag);
	BOOST_TEST(handle.has_error());
	const auto problem = parent_problem(handle);
	BOOST_REQUIRE(problem);
	BOOST_TEST(problem->kind == std::string(res::diagnostic_kind::missing_parent));
	const std::string expected = std::format(
		"desc '{}': '__parent' names the guid {}, which no file holds, and no path", tag.view(), res::to_text(unknown));
	BOOST_TEST(problem->reason == expected);
}

// The parent is resolved once, when its dependency is collected: a rebind of the guid before the file deserializes
// leaves it the file that was loaded for it, not one deserialize would find now.
BOOST_AUTO_TEST_CASE(ARebindOfTheParentsGuid_BetweenCollectAndDeserialize_KeepsTheParentThatWasLoaded)
{
	const res::asset_id id{ 0x6f1c0b5200004000ull, 0x800000000000096cull };
	const auto first = put("rebind_first.prefab.desc", prefab_with_children(R"({"name":"from_first"})"));
	const auto second = put("rebind_second.prefab.desc", prefab_with_children(R"({"name":"from_second"})"));
	rs->set_asset_index(std::make_shared<one_file_index>(first, id));
	const auto child_tag = put("rebind_child.prefab.desc", R"({"__type":"prefab_desc","__version":5,"__layer":2,)"
		+ parent_by_guid(id, "rebind_stale.prefab.desc") + "}");

	// As far as the child waiting for its parent, which has loaded: the child's deserialize is queued, not run.
	auto child = rs->require<desc::desc_base>(child_tag);
	bool parent_loaded = false;
	for (int step = 0; step < 256 && !parent_loaded; ++step) {
		if (!tasks.run_one(ds::lane::compute) && !tasks.run_one(ds::lane::io)) {
			tasks.drain_main();
		}
		const auto status = child.get_control_block()->status.load();
		parent_loaded = status == core::res::res_status::processing && rs->require<desc::desc_base>(first).is_ready();
	}
	BOOST_REQUIRE(parent_loaded);
	BOOST_REQUIRE(!child.is_ready());

	rs->set_asset_index(std::make_shared<one_file_index>(second, id));
	rs->apply_asset_batch(rs->delivering_batch(), {});
	pump();

	BOOST_REQUIRE(child.is_ready());
	const auto loaded = std::dynamic_pointer_cast<scn::prefab_desc>(child.get());
	BOOST_REQUIRE(loaded);
	BOOST_TEST(loaded->get_parent() == first);
	BOOST_REQUIRE(loaded->get_root().children.size() == 1u);
	BOOST_TEST(loaded->get_root().children[0].name == "from_first");
	rs->set_asset_index(nullptr);
}

// The parent read by its guid is the file's tag, so the reference graph (#958) finds it under the same node as the
// file's own load: a cycle through it is found whichever of the two loads first.
BOOST_AUTO_TEST_CASE(ACycleThroughAParentWrittenByGuid_IsFound_WhicheverLoadsFirst)
{
	for (const bool base_first : { true, false }) {
		const std::string prefix = base_first ? "gb_" : "gv_";
		const res::asset_id id{ 0x6f1c0b5200004000ull, base_first ? 0x8000000000000966ull : 0x8000000000000967ull };
		const auto variant_tag = tag_of(prefix + "variant.prefab.desc");
		const auto base = put(prefix + "base.prefab.desc",
			prefab_with_children(instance_child("back", prefix + "variant.prefab.desc")));
		put(prefix + "variant.prefab.desc", R"({"__type":"prefab_desc","__version":5,"__layer":2,)"
			+ parent_by_guid(id, prefix + "stale.prefab.desc") + "}");
		rs->set_asset_index(std::make_shared<one_file_index>(base, id));

		std::weak_ptr<desc::desc_base> watched;
		{
			auto earlier = rs->require<desc::desc_base>(base_first ? base : variant_tag);
			auto later = rs->require<desc::desc_base>(base_first ? variant_tag : base);
			pump();
			const auto& variant = base_first ? later : earlier;
			const auto& held_base = base_first ? earlier : later;
			BOOST_TEST(variant.has_error());
			BOOST_REQUIRE(held_base.is_ready());
			watched = held_base.get();

			res::diagnostics_collector collector;
			variant.collect_into(collector);
			const auto items = collector.items();
			const auto cycle = std::ranges::find_if(items, [](const res::diagnostic& d) {
				return d.kind == res::diagnostic_kind::cycle;
			});
			BOOST_REQUIRE((cycle != items.end()));
			BOOST_TEST(cycle->json_path == "/__parent");
			BOOST_TEST(cycle->reason == res::reference_cycle_text(base.view(), cycle_chain(variant_tag, base)));
		}
		pump();
		BOOST_TEST(watched.expired());
		rs->set_asset_index(nullptr);
	}
}

BOOST_AUTO_TEST_CASE(APrefabThatRefersToItselfByGuid_IsRefusedTheSameWay)
{
	const auto tag = tag_of("by_guid.prefab.desc");
	const res::asset_id id{ 0x6f1c0b5200004000ull, 0x8000000000000952ull };
	rs->set_asset_index(std::make_shared<one_file_index>(tag, id));
	const std::string guid = res::to_text(id);
	// The second one carries a path the file no longer has: the guid decides.
	put("by_guid.prefab.desc", prefab_with_children(
		parent_child("bare", R"({"guid":")" + guid + R"("})") + ","
		+ parent_child("moved", R"({"guid":")" + guid + R"(","path":"memory://t/old_name.prefab.desc"})")));

	std::weak_ptr<desc::desc_base> watched;
	{
		auto handle = require_loaded<desc::desc_base>(tag);
		BOOST_REQUIRE(handle.is_ready());
		watched = handle.get();
		BOOST_TEST(reference_refused(handle, 0));
		BOOST_TEST(reference_refused(handle, 1));
		BOOST_TEST((self_references(handle) == std::vector<std::string>{
			"/children/0/components/ref/__parent", "/children/1/components/ref/__parent" }));
	}
	pump();
	BOOST_TEST(watched.expired());
	rs->set_asset_index(nullptr);
}

BOOST_AUTO_TEST_CASE(APrefabThatRefersToItselfThroughAnAlias_IsRefusedTheSameWay)
{
	const auto tag = put("named.prefab.desc", prefab_with_children(instance_child("again", "nick.prefab.desc")));
	rs->register_alias(tag_of("nick.prefab.desc"), tag);

	std::weak_ptr<desc::desc_base> watched;
	{
		auto handle = require_loaded<desc::desc_base>(tag);
		BOOST_REQUIRE(handle.is_ready());
		watched = handle.get();
		BOOST_TEST(reference_refused(handle, 0));
		BOOST_TEST((self_references(handle) == std::vector<std::string>{ "/children/0/components/ref" }));
	}
	pump();
	BOOST_TEST(watched.expired());
}

BOOST_AUTO_TEST_CASE(HotReload_AFileRewrittenToReferToItself_IsRefusedTheSameWay)
{
	const auto tag = put("turn.prefab.desc", prefab_with_children(R"({"name":"again"})"));
	entt::registry reg;
	const auto root = reg.create();
	{
		auto before = require_loaded<desc::desc_base>(tag);
		const auto prefab = std::dynamic_pointer_cast<scn::prefab_desc>(before.get());
		BOOST_REQUIRE(prefab);
		BOOST_TEST(self_references(before).empty());
		scn::assemble_prefab(*assembler, reg, root, *prefab, "turn", tag);
	}
	BOOST_REQUIRE(reg.valid(child_named(reg, root, "again")));

	put("turn.prefab.desc", prefab_with_children(instance_child("again", "turn.prefab.desc")));
	rs->signal_changed(tag);
	pump();
	auto changed = require_loaded<desc::desc_base>(tag);
	BOOST_REQUIRE(changed.get_sync());
	BOOST_TEST(reference_refused(changed, 0));
	BOOST_TEST((self_references(changed) == std::vector<std::string>{ "/children/0/components/ref" }));

	scn::trigger_hot_reload(*assembler, reg, changed);

	const auto again = child_named(reg, root, "again");
	BOOST_REQUIRE(reg.valid(again));
	BOOST_TEST(child_names(reg, again).empty());
	BOOST_TEST(spawned_nodes(reg) == 1u);
}

BOOST_AUTO_TEST_CASE(APrefabThatRefersToItself_IsSavedWithTheReferenceItHad)
{
	const auto tag = put("keep.prefab.desc", prefab_with_children(
		instance_child("bare", "keep.prefab.desc") + "," + parent_child("typed", R"("memory://t/keep.prefab.desc")")));
	auto handle = require_loaded<desc::desc_base>(tag);
	const auto prefab = std::dynamic_pointer_cast<scn::prefab_desc>(handle.get());
	BOOST_REQUIRE(prefab);
	BOOST_REQUIRE(reference_refused(handle, 0));
	BOOST_REQUIRE(reference_refused(handle, 1));

	json::object out;
	prefab->serialize(out);

	const auto& children = out.at("children").as_array();
	BOOST_REQUIRE(children.size() == 2u);
	const auto& bare = children[0].at("components").at("ref");
	BOOST_REQUIRE(bare.is_string());
	BOOST_TEST(json::value_to<std::string>(bare) == tag.string());
	const auto& typed = children[1].at("components").at("ref").at("__parent");
	BOOST_REQUIRE(typed.is_string());
	BOOST_TEST(json::value_to<std::string>(typed) == tag.string());
}

BOOST_AUTO_TEST_CASE(RefusedTag_OfARefusedHandle_IsTheReferenceItRefused_AndItsOwnTagStaysEmpty)
{
	const auto tag = put("named_back.prefab.desc", prefab_with_children(instance_child("again", "named_back.prefab.desc")));
	auto handle = require_loaded<desc::desc_base>(tag);
	const auto prefab = std::dynamic_pointer_cast<scn::prefab_desc>(handle.get());
	BOOST_REQUIRE(prefab);
	BOOST_REQUIRE(reference_refused(handle, 0));

	const auto& refused = prefab->get_root().children[0].components.at("ref").parent_desc;
	BOOST_TEST(!refused.get_tag().is_valid());
	BOOST_TEST((res::refused_tag(refused) == tag));

	const auto made = rs->refused<desc::desc_base>(tag_of("made.desc"), "refused by the test");
	BOOST_TEST(!made.get_tag().is_valid());
	BOOST_TEST((res::refused_tag(made) == tag_of("made.desc")));
}

BOOST_AUTO_TEST_CASE(RefusedTag_OfAnyOtherHandle_IsItsOwnTag)
{
	const auto tag = put("plain.desc", R"({"__type":"stat_desc","hp":5})");
	const auto loaded = require_loaded<desc::desc_base>(tag);
	BOOST_REQUIRE(loaded.is_ready());
	BOOST_TEST((res::refused_tag(loaded) == tag));
	BOOST_TEST(!res::refused_tag(res::res_handle<desc::desc_base>{}).is_valid());
}

// A record's value is content of the file the record is written in, not of the prefab below whose instance it adds a
// node (#952): its reference to that file itself is refused as one, so the node expands nothing.
BOOST_AUTO_TEST_CASE(ANodeARecordAddsBelowAnInstance_ThatInstantiatesTheRecordsOwnFile_IsRefused)
{
	put("leaf.prefab.desc", prefab_with_children(R"({"name":"tip"})"));
	const auto tag = put("grows_itself.prefab.desc", prefab_with_children(
		R"({"name":"n","components":{"ref":"memory://t/leaf.prefab.desc"},"overrides":[{"target":[],"op":"add_node","value":)"
		R"({"__id":"00000000000000e2","name":"added","components":{"ref":"memory://t/grows_itself.prefab.desc"}}}]})"));
	auto grows = load<scn::prefab_desc>(tag);
	BOOST_REQUIRE(grows);

	std::mutex logged_mutex;
	std::vector<std::string> logged;
	{
		const auto sink = engine::add_log_sink([&](std::string_view, engine::log_level level, std::string_view message) {
			if (level != engine::log_level::warn || message.find("refers to itself") == std::string_view::npos) return;
			std::lock_guard lock(logged_mutex);
			logged.emplace_back(message);
		});
		entt::registry reg;
		auto root = reg.create();
		scn::assemble_prefab(*assembler, reg, root, *grows, "grows_itself", tag);

		const auto n = child_named(reg, root, "n");
		BOOST_REQUIRE(reg.valid(n));
		BOOST_TEST((child_names(reg, n) == std::vector<std::string>{ "tip", "added" }));
		const auto added = child_named(reg, n, "added");
		BOOST_REQUIRE(reg.valid(added));
		BOOST_TEST(child_names(reg, added).empty());
		BOOST_TEST(!reg.all_of<scn::prefab_instance>(added));
		BOOST_TEST(spawned_nodes(reg) == 3u);
	}
	// Refused when the record was read (#952), not only later as a prefab that is open already (#924).
	const std::vector<std::string> self_references = [&] {
		std::lock_guard lock(logged_mutex);
		return logged;
	}();
	BOOST_REQUIRE(!self_references.empty());
	BOOST_TEST(std::ranges::all_of(self_references, [&] (const std::string& line) { return line.find(tag.string()) != std::string::npos; }));
}

// ---------------------------------------------------------------- a caller names the file of its node (#993)

namespace {

// A file whose node `n` instantiates leaf.prefab.desc and adds, by a record, a node `added` that instantiates `added_prefab`.
std::string grown_with(std::string_view added_prefab)
{
	return prefab_with_children(
		R"({"__id":"00000000000000c1","name":"n","components":{"ref":"memory://t/leaf.prefab.desc"},"overrides":[{"target":[],"op":"add_node","value":)"
		R"({"__id":"00000000000000e1","name":"added","components":{"ref":"memory://t/)" + std::string(added_prefab) + R"("}}}]})");
}

// Counts the log lines of `level` that hold `needle`; resource io threads log too (#978).
class log_count
{
public:
	log_count(engine::log_level level, std::string needle)
		: m_level(level)
		, m_needle(std::move(needle))
		, m_sink(engine::add_log_sink([this] (std::string_view, engine::log_level at, std::string_view message) {
			if (at != m_level || message.find(m_needle) == std::string_view::npos) return;
			std::lock_guard lock(m_mutex);
			++m_count;
		}))
	{}

	std::size_t count() const
	{
		std::lock_guard lock(m_mutex);
		return m_count;
	}

private:
	const engine::log_level m_level;
	const std::string m_needle;
	mutable std::mutex m_mutex;
	std::size_t m_count = 0;
	// Last: removed before what it reads and writes goes.
	engine::log_sink_handle m_sink;
};

}

// The file the node is content of is open, not the prefab the node instantiates: a record of that file that instantiates
// the same prefab again is the file's content and expands. Without the file the record is read as the prefab's own.
BOOST_AUTO_TEST_CASE(Reconcile_WithTheNodesFile_ExpandsARecordThatInstantiatesTheNodesPrefabAgain_WithoutItRefusesIt)
{
	const auto leaf_tag = put("leaf.prefab.desc", prefab_with_children(R"({"name":"tip"})"));
	const auto file_tag = put("grown.prefab.desc", grown_with("leaf.prefab.desc"));
	auto grown = load<scn::prefab_desc>(file_tag);
	BOOST_REQUIRE(grown);
	const auto& node = grown->get_root().children.at(0);

	entt::registry reg;
	const auto known = reg.create();
	scn::reconcile(*assembler, reg, known, node, scn::reconcile_mode::spawn, file_tag);
	BOOST_TEST((child_names(reg, known) == std::vector<std::string>{ "tip", "added" }));
	BOOST_REQUIRE(reg.all_of<scn::prefab_instance>(known));
	BOOST_TEST(reg.get<scn::prefab_instance>(known).content_of == file_tag);
	const auto added = child_named(reg, known, "added");
	BOOST_REQUIRE(reg.valid(added));
	BOOST_TEST((child_names(reg, added) == std::vector<std::string>{ "tip" }));
	BOOST_REQUIRE(reg.all_of<scn::prefab_instance>(added));
	BOOST_TEST(reg.get<scn::prefab_instance>(added).source_prefab == leaf_tag);
	BOOST_TEST(reg.get<scn::prefab_instance>(added).content_of == file_tag);

	const log_count refusals(engine::log_level::warn, "refers to itself");
	const auto unknown = reg.create();
	scn::reconcile(*assembler, reg, unknown, node, scn::reconcile_mode::spawn);
	BOOST_TEST((child_names(reg, unknown) == std::vector<std::string>{ "tip", "added" }));
	BOOST_TEST(reg.get<scn::prefab_instance>(unknown).content_of.string().empty());
	const auto refused = child_named(reg, unknown, "added");
	BOOST_REQUIRE(reg.valid(refused));
	BOOST_TEST(child_names(reg, refused).empty());
	BOOST_TEST(!reg.all_of<scn::prefab_instance>(refused));
	BOOST_TEST(refusals.count() > 0u);
}

// The named file is open: a record of it that instantiates the file itself is refused, as in a spawn of the file.
BOOST_AUTO_TEST_CASE(Reconcile_WithTheNodesFile_RefusesARecordThatInstantiatesThatFile)
{
	put("leaf.prefab.desc", prefab_with_children(R"({"name":"tip"})"));
	const auto file_tag = put("grows_itself.prefab.desc", grown_with("grows_itself.prefab.desc"));
	auto grows = load<scn::prefab_desc>(file_tag);
	BOOST_REQUIRE(grows);

	const log_count refusals(engine::log_level::warn, "refers to itself");
	entt::registry reg;
	const auto e = reg.create();
	scn::reconcile(*assembler, reg, e, grows->get_root().children.at(0), scn::reconcile_mode::spawn, file_tag);

	BOOST_TEST((child_names(reg, e) == std::vector<std::string>{ "tip", "added" }));
	const auto added = child_named(reg, e, "added");
	BOOST_REQUIRE(reg.valid(added));
	BOOST_TEST(child_names(reg, added).empty());
	BOOST_TEST(!reg.all_of<scn::prefab_instance>(added));
	BOOST_TEST(spawned_nodes(reg) == 2u);
	BOOST_TEST(refusals.count() > 0u);
}

BOOST_AUTO_TEST_CASE(ExpandInstance_WithTheNodesFile_KeepsARecordThatInstantiatesTheNodesPrefabAgain_WithoutItRefusesIt)
{
	const auto leaf_tag = put("leaf.prefab.desc", prefab_with_children(R"({"name":"tip"})"));
	const auto file_tag = put("grown.prefab.desc", grown_with("leaf.prefab.desc"));
	auto grown = load<scn::prefab_desc>(file_tag);
	BOOST_REQUIRE(grown);
	const auto& node = grown->get_root().children.at(0);

	// What `added` instantiates once it is expanded in turn, as reconcile does with a child.
	const auto source_of_added = [&] (const scn::prefab_desc::prefab_node& expanded) {
		const auto added = std::ranges::find_if(expanded.children, [] (const auto& child) { return child.name == "added"; });
		BOOST_REQUIRE(added != expanded.children.end());
		scn::prefab_desc::prefab_node deeper;
		res::tag source;
		scn::expand_instance(*assembler, *added, deeper, source);
		return source;
	};

	scn::prefab_desc::prefab_node known;
	res::tag known_source;
	BOOST_REQUIRE(scn::expand_instance(*assembler, node, known, known_source, file_tag));
	BOOST_TEST(known_source == leaf_tag);
	BOOST_TEST(source_of_added(known) == leaf_tag);

	const log_count refusals(engine::log_level::warn, "refers to itself");
	scn::prefab_desc::prefab_node unknown;
	res::tag unknown_source;
	BOOST_REQUIRE(scn::expand_instance(*assembler, node, unknown, unknown_source));
	BOOST_TEST(unknown_source == leaf_tag);
	BOOST_TEST(source_of_added(unknown).string().empty());
	BOOST_TEST(refusals.count() > 0u);
}

BOOST_AUTO_TEST_CASE(ExpandInstance_WithTheNodesFile_RefusesARecordThatInstantiatesThatFile)
{
	put("leaf.prefab.desc", prefab_with_children(R"({"name":"tip"})"));
	const auto file_tag = put("grows_itself.prefab.desc", grown_with("grows_itself.prefab.desc"));
	auto grows = load<scn::prefab_desc>(file_tag);
	BOOST_REQUIRE(grows);

	const log_count refusals(engine::log_level::warn, "refers to itself");
	scn::prefab_desc::prefab_node expanded;
	res::tag source;
	BOOST_REQUIRE(scn::expand_instance(*assembler, grows->get_root().children.at(0), expanded, source, file_tag));
	const auto added = std::ranges::find_if(expanded.children, [] (const auto& child) { return child.name == "added"; });
	BOOST_REQUIRE(added != expanded.children.end());
	scn::prefab_desc::prefab_node deeper;
	res::tag added_source;
	scn::expand_instance(*assembler, *added, deeper, added_source);
	BOOST_TEST(added_source.string().empty());
	BOOST_TEST(refusals.count() > 0u);
}

// The live instance node remembers the file it is content of and a hot reload opens it again, so the node its record adds
// keeps the prefab it instantiates (before #993 the reload read the record as the prefab's own and dropped its subtree).
BOOST_AUTO_TEST_CASE(HotReload_OfAnInstanceNode_WhoseRecordInstantiatesItsPrefabAgain_KeepsTheAddedSubtree)
{
	const auto leaf_tag = put("leaf.prefab.desc", prefab_with_children(R"({"name":"tip"})"));
	const auto host_tag = put("grown.prefab.desc", grown_with("leaf.prefab.desc"));
	auto host = load<scn::prefab_desc>(host_tag);
	BOOST_REQUIRE(host);

	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *host, "grown", host_tag);
	BOOST_TEST(reg.get<scn::prefab_instance>(root).content_of.string().empty()); // a plain root

	const auto n = child_named(reg, root, "n");
	BOOST_REQUIRE(reg.valid(n));
	BOOST_REQUIRE(reg.all_of<scn::prefab_instance>(n));
	BOOST_TEST(reg.get<scn::prefab_instance>(n).content_of == host_tag);
	const auto added = child_named(reg, n, "added");
	BOOST_REQUIRE(reg.valid(added));
	BOOST_REQUIRE(reg.all_of<scn::prefab_instance>(added));
	BOOST_TEST(reg.get<scn::prefab_instance>(added).content_of == host_tag);
	BOOST_TEST((child_names(reg, added) == std::vector<std::string>{ "tip" }));

	put("leaf.prefab.desc", prefab_with_children(R"({"name":"tip2"})"));
	rs->signal_changed(leaf_tag);
	pump();
	scn::trigger_hot_reload(*assembler, reg, require_loaded<desc::desc_base>(leaf_tag));

	BOOST_TEST((child_named(reg, root, "n") == n));
	BOOST_TEST(child_names(reg, n).size() == 2u);
	BOOST_TEST(reg.valid(child_named(reg, n, "tip2")));
	BOOST_TEST((child_named(reg, n, "added") == added));
	BOOST_REQUIRE(reg.all_of<scn::prefab_instance>(added));
	BOOST_TEST(reg.get<scn::prefab_instance>(added).source_prefab == leaf_tag);
	BOOST_TEST((child_names(reg, added) == std::vector<std::string>{ "tip2" }));
	BOOST_TEST(reg.get<scn::prefab_instance>(n).content_of == host_tag);
}

// A file open in the running spawn is not opened again by code that names it from inside that spawn (#993).
BOOST_AUTO_TEST_CASE(Reconcile_WithAFileOpenInTheRunningSpawn_IsRefused_AndBuildsNothing)
{
	const auto file_tag = put("outer.prefab.desc",
		R"({"__type":"prefab_desc","__version":5,"components":{"stat":{"__type":"stat_desc","hp":1}}})");
	auto outer = load<scn::prefab_desc>(file_tag);
	BOOST_REQUIRE(outer);

	scn::prefab_desc::prefab_node inner;
	inner.name = "inner";
	scn::prefab_desc::prefab_node kid;
	kid.name = "kid";
	inner.children.push_back(kid);
	// The outer file's component is built while the file is open: its spawner hands a node of that file to reconcile.
	entt::entity reached = entt::null;
	assembler->register_desc_spawner("stat_desc", [&] (entt::registry& r, entt::entity, const desc::desc_base&, std::string_view) {
		reached = r.create();
		scn::reconcile(*assembler, r, reached, inner, scn::reconcile_mode::spawn, file_tag);
	});

	const log_count refusals(engine::log_level::error, "it is not built again");
	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *outer, "outer", file_tag);

	BOOST_REQUIRE(reg.valid(reached));
	BOOST_TEST(child_names(reg, reached).empty());
	BOOST_TEST(refusals.count() == 1u);
}

// The changed prefab's content that refers back to the file the live instance node is content of is refused on a reload,
// as on a spawn of that file: the file is open while the node is rebuilt (#993).
BOOST_AUTO_TEST_CASE(HotReload_OfAnInstanceNode_RefusesAReferenceBackToTheFileItIsContentOf)
{
	const auto leaf_tag = put("leaf.prefab.desc", prefab_with_children(R"({"name":"tip"})"));
	const auto host_tag = put("host.prefab.desc", prefab_with_children(instance_child("n", "leaf.prefab.desc")));
	auto host = load<scn::prefab_desc>(host_tag);
	BOOST_REQUIRE(host);

	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *host, "host", host_tag);
	const auto n = child_named(reg, root, "n");
	BOOST_REQUIRE(reg.valid(n));
	BOOST_REQUIRE(reg.get<scn::prefab_instance>(n).content_of == host_tag);

	put("leaf.prefab.desc", prefab_with_children(instance_child("back", "host.prefab.desc")));
	rs->signal_changed(leaf_tag);
	pump();
	scn::trigger_hot_reload(*assembler, reg, require_loaded<desc::desc_base>(leaf_tag));

	BOOST_TEST((child_named(reg, root, "n") == n));
	BOOST_TEST((child_names(reg, n) == std::vector<std::string>{ "back" }));
	const auto back = child_named(reg, n, "back");
	BOOST_REQUIRE(reg.valid(back));
	BOOST_TEST(!reg.all_of<scn::prefab_instance>(back));
	BOOST_TEST(child_names(reg, back).empty());
	BOOST_TEST(spawned_nodes(reg) == 2u);

	// A spawn of the host refuses it at the same node.
	entt::registry fresh;
	auto fresh_root = fresh.create();
	scn::assemble_prefab(*assembler, fresh, fresh_root, *host, "host", host_tag);
	BOOST_TEST(spawned_nodes(fresh) == 2u);
}

// ---------------------------------------------------------------- what an outer file hands down to a nested instance (#2021)

namespace {

// A level with one instance of squad, n.
struct live_level
{
	entt::entity top = entt::null;

	entt::entity c1(entt::registry& reg) const
	{
		const entt::entity n = child_named(reg, top, "n");
		BOOST_REQUIRE(reg.valid(n));
		const entt::entity found = child_named(reg, n, "c1");
		BOOST_REQUIRE(reg.valid(found));
		return found;
	}
};

struct handed_down_fixture : nested_root_fixture
{
	res::tag put_and_signal(std::string_view name, std::string_view text)
	{
		const res::tag tag = put(std::string(name), std::string(text));
		rs->signal_changed(tag);
		pump();
		return tag;
	}

	live_level spawn_level(const std::string& records, bool in_a_file = true)
	{
		const res::tag tag = put_and_signal("level.prefab.desc", prefab_with_children(
			R"({"__id":"00000000000000f1","name":"n","components":{"ref":"memory://t/squad.prefab.desc"},"overrides":[)" + records + "]}"));
		const auto desc = load<scn::prefab_desc>(tag);
		BOOST_REQUIRE(desc);
		live_level level{ reg.create() };
		scn::assemble_prefab(*assembler, reg, level.top, *desc, "level", in_a_file ? tag : res::tag{});
		return level;
	}

	void reload(std::string_view name, std::string_view text)
	{
		const res::tag tag = put_and_signal(name, text);
		scn::trigger_hot_reload(*assembler, reg, require_loaded<desc::desc_base>(tag));
	}
};

}

BOOST_FIXTURE_TEST_SUITE(RecordsHandedDown, handed_down_fixture)

// The loader does not see references inside add_node: these two files instantiate each other through them.
BOOST_AUTO_TEST_CASE(PrefabsThatInstantiateEachOtherThroughAddedNodes_AreBuiltOnce)
{
	const auto looped = [](std::string_view other) {
		return std::format(R"({{"__type":"prefab_desc","__version":3,"components":{{"body":"memory://t/empty.prefab.desc"}},"overrides":[
			{{"target":[],"op":"add_node","value":{{"__id":"00000000000000b1","name":"k","components":{{"body":"memory://t/{}"}}}}}},
			{{"target":[],"op":"add_node","value":{{"__id":"00000000000000b1","name":"k","children":[{{"__id":"00000000000000b2","name":"w"}}]}}}}]}})", other);
	};
	put("empty.prefab.desc", R"({"__type":"prefab_desc","__version":3})");
	const auto tag = put("left.prefab.desc", looped("right.prefab.desc"));
	put("right.prefab.desc", looped("left.prefab.desc"));
	const auto left = load<scn::prefab_desc>(tag);
	BOOST_REQUIRE(left);

	root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *left, "left", tag);

	BOOST_TEST((child_names(reg, root) == std::vector<std::string>{ "k" }));
	const entt::entity k = child_named(reg, root, "k");
	BOOST_REQUIRE(reg.valid(k));
	BOOST_TEST((child_names(reg, k) == std::vector<std::string>{ "k", "w" }));
	BOOST_TEST((child_names(reg, child_named(reg, k, "k")) == std::vector<std::string>{ "w" }));
}

// The nested root of the model has a record that says so in the log each time the model is expanded.
BOOST_AUTO_TEST_CASE(ALayerOverManyChildrenOfANestedInstance_ExpandsItOnce)
{
	constexpr int count = 40;
	std::string parts;
	std::string layer;
	for (int i = 0; i < count; ++i) {
		const std::string id = std::format("{:016x}", 0x100 + i);
		parts += std::format(R"({}{{"__id":"{}","name":"part{}","transform":{{"scale":[2,2,2]}}}})", i ? "," : "", id, i);
		layer += std::format(R"({}{{"__id":"{}","name":"part{}","transform":{{"position":[{},0,0]}}}})", i ? "," : "", id, i, i + 1);
	}
	put("parts.prefab.desc", std::format(R"({{"__type":"prefab_desc","__version":3,
		"components":{{"stat":{{"__type":"stat_desc"}}}},"children":[{}]}})", parts));
	put("robot.prefab.desc", R"({"__type":"prefab_desc","__version":3,"components":{"parts":"memory://t/parts.prefab.desc"},
		"overrides":[{"target":[],"component":"stat","path":"","value":5}]})");

	const log_count expansions(engine::log_level::warn, "can only be merged with an object at ''");
	const entt::entity c1 = spawn_c1(std::format(R"({{"target":[],"op":"add_node","value":{{"__id":"00000000000000c1","name":"c1","children":[{}]}}}})", layer));

	BOOST_TEST(expansions.count() == 1u);
	BOOST_TEST(child_names(reg, c1).size() == static_cast<std::size_t>(count));
	const entt::entity last = child_named(reg, c1, std::format("part{}", count - 1));
	BOOST_REQUIRE(reg.valid(last));
	BOOST_TEST((translation_of(reg, last) == glm::vec3{ static_cast<float>(count), 0, 0 }));
	BOOST_TEST(scale_x_of(reg, last) == 2.0f, boost::test_tools::tolerance(1e-5f));
}

// The record is content of the level, for which squad is not open: the node it adds inside the robot that squad holds may be a squad.
BOOST_AUTO_TEST_CASE(ANodeTheLevelAddsInsideTheModel_InstantiatesThePrefabInBetween_AlsoAfterAReload)
{
	const std::string hand = R"({"__id":"00000000000000a7","name":"hand","components":{"held":"memory://t/squad.prefab.desc"}})";
	const std::vector<std::string> ways{
		R"({"target":[],"op":"add_node","value":{"__id":"00000000000000c1","children":[{"__id":"00000000000000a1","children":[)" + hand + "]}]}}",
		on_c1(R"("op":"add_node","value":{"__id":"00000000000000a1","children":[)" + hand + "]}"),
		R"({"target":["00000000000000c1","00000000000000a1"],"op":"add_node","value":)" + hand + "}",
	};
	for (const std::string& way : ways) {
		BOOST_TEST_CONTEXT(way) {
			put_and_signal("robot.prefab.desc", ROBOT_PREFAB);
			const live_level level = spawn_level(way);
			const auto held = [&] {
				const entt::entity arm = child_named(reg, level.c1(reg), "arm");
				BOOST_REQUIRE(reg.valid(arm));
				const entt::entity node = child_named(reg, arm, "hand");
				BOOST_REQUIRE(reg.valid(node));
				return child_names(reg, node);
			};
			BOOST_TEST((held() == std::vector<std::string>{ "c1" }));

			reload("robot.prefab.desc", R"({"__type":"prefab_desc","__version":3,"children":[{"__id":"00000000000000a1","name":"arm"}]})");
			BOOST_TEST((held() == std::vector<std::string>{ "c1" }));
		}
	}
}

// A prefab put on a node that was there does not take the node out of the prefabs it is inside: what it held would open them again.
BOOST_AUTO_TEST_CASE(APrefabThatPutsItselfInThroughRecords_Ends)
{
	const std::string other = R"("path":"","value":"memory://t/other.prefab.desc"})";
	const std::string itself = R"([{"target":[],"op":"add_node","value":{"__id":"00000000000000e1","name":"x","components":{"ref":"memory://t/squad.prefab.desc"},"overrides":[)";
	const std::string on_body = R"({"target":["00000000000000c1"],"component":"body",)" + other;
	const std::string on_plain = R"({"target":["00000000000000c1"],"component":"held",)" + other;
	const std::string robot_with = R"("components":{"body":"memory://t/robot.prefab.desc"},"overrides":)";
	const std::vector<std::pair<std::string, std::string>> cases{
		{ R"({"__id":"00000000000000c1","name":"c1",)" + robot_with + itself + on_body + "]}}]}", on_body },
		{ R"({"__id":"00000000000000c1","name":"c1","children":[{"__id":"00000000000000c2","name":"kid",)" + robot_with + itself + on_plain + "]}}]}]}", on_plain },
	};
	put("other.prefab.desc", prefab_with_children(R"({"__id":"00000000000000b7","name":"part"})"));
	scn::spawn_limits few;
	few.nodes_per_spawn = 200;
	const spawn_limits_scope limits(few);
	for (const auto& [content, record] : cases) {
		BOOST_TEST_CONTEXT(content) {
			put_and_signal("squad.prefab.desc", prefab_with_children(content));
			const log_count cut(engine::log_level::error, "builds more than");
			const live_level level = spawn_level(record);
			BOOST_TEST(cut.count() == 0u);
			const entt::entity c1 = level.c1(reg);
			BOOST_TEST(reg.valid(child_named(reg, c1, "part")));
			const entt::entity kid = child_named(reg, c1, "kid");
			const entt::entity x = child_named(reg, reg.valid(kid) ? kid : c1, "x");
			BOOST_REQUIRE(reg.valid(x));
			BOOST_TEST(child_names(reg, x).empty());
		}
	}
}

BOOST_AUTO_TEST_CASE(PrefabsThatAddEachOtherWithoutEnd_AreCutByTheInstancesOnOnePath)
{
	for (const test_util::endless_prefabs& one : test_util::prefabs_without_end()) {
		BOOST_TEST_CONTEXT(std::string(one.name)) {
			scn::spawn_limits few;
			few.nodes_per_spawn = 20'000;
			const spawn_limits_scope limits(few);
			const std::string folder = "memory://t/" + std::string(one.name) + "_";
			for (const auto& [file, text] : test_util::as_prefab_files(one, folder)) put(file.substr(std::string_view{ "memory://t/" }.size()), text);
			const res::tag tag{ folder + "L.prefab.desc" };
			const auto level = load<scn::prefab_desc>(tag);
			BOOST_REQUIRE(level);

			const log_count cut(engine::log_level::error, "prefab instances stand one inside another");
			entt::registry world;
			scn::assemble_prefab(*assembler, world, world.create(), *level, "level", tag);
			BOOST_TEST(cut.count() > 0u);
		}
	}
}

// Instances on nodes one below another in one file are a tree of attachments, not a loop: more of them than the nesting depth is fine.
BOOST_AUTO_TEST_CASE(ALongChainOfInstancesInOneFile_IsBuiltWhole)
{
	constexpr int count = 40;
	put("link.prefab.desc", R"({"__type":"prefab_desc","__version":3})");
	std::string chain;
	for (int i = count; i > 0; --i) {
		chain = std::format(R"({{"__id":"{:016x}","name":"link","components":{{"ref":"memory://t/link.prefab.desc"}},"children":[{}]}})", i, chain);
	}
	const auto tag = put("chain.prefab.desc", prefab_with_children(chain));
	const auto desc = load<scn::prefab_desc>(tag);
	BOOST_REQUIRE(desc);
	root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *desc, "chain", tag);
	entt::entity at = root;
	for (int i = 0; i < count; ++i) {
		at = child_named(reg, at, "link");
		BOOST_REQUIRE(reg.valid(at));
		BOOST_REQUIRE(reg.all_of<scn::prefab_instance>(at));
	}
}

// The level only moves a node inside c1: a reload of the model rebuilds c1 alone, what the game did beside it stays.
BOOST_AUTO_TEST_CASE(AReloadOfTheModel_ThatTheLevelOnlyMovesOrEdits_LeavesItsNeighboursAlone)
{
	put_and_signal("squad.prefab.desc", prefab_with_children(R"({"__id":"00000000000000c1","name":"c1","components":{"body":"memory://t/robot.prefab.desc"}},
		{"__id":"00000000000000c2","name":"c2","components":{"body":"memory://t/robot.prefab.desc"}},{"__id":"00000000000000c3","name":"c3"},
		{"__id":"00000000000000c4","name":"c4"})"));
	const live_level level = spawn_level(R"({"target":["00000000000000c1","00000000000000a1"],"component":"transform","path":"/position","value":[3,3,3]},)"
		+ on_c1(R"("component":"stat","path":"","value":{"hp":5})") + "," + on_c1(R"("component":"stat","path":"/label","value":"level")"));
	const entt::entity n = child_named(reg, level.top, "n");
	const entt::entity c3 = child_named(reg, n, "c3");
	reg.get<scn::local_transform>(c3).local = glm::translate(glm::mat4{ 1.0f }, glm::vec3{ 9, 0, 0 });
	reg.destroy(child_named(reg, n, "c4"));
	const auto live_children = [&] {
		return std::ranges::count_if(reg.get<scn::children_component>(n).children, [&](entt::entity child) { return reg.valid(child); });
	};
	BOOST_REQUIRE(live_children() == 3);

	reload("robot.prefab.desc", R"({"__type":"prefab_desc","__version":3,"components":{"stat":{"__type":"stat_desc","hp":11,"limits":{"min":2,"max":8}}},
		"children":[{"__id":"00000000000000a1","name":"arm"}]})");

	BOOST_TEST((translation_of(reg, c3) == glm::vec3{ 9, 0, 0 }));
	BOOST_TEST(live_children() == 3); // c4 did not come back
	const entt::entity c1 = level.c1(reg);
	BOOST_TEST(stat(c1).hp == 5);
	BOOST_TEST(stat(c1).label == "level");
	BOOST_TEST(stat(c1).limit_max == 8);
	BOOST_TEST((translation_of(reg, child_named(reg, c1, "arm")) == glm::vec3{ 3, 3, 3 }));
	BOOST_TEST(stat(child_named(reg, n, "c2")).hp == 11);
}

// c1 has a record of squad, which may not instantiate squad, beside one of the level: a reload tells them apart as the spawn does.
BOOST_AUTO_TEST_CASE(AReloadOfTheModel_WithRecordsOfTwoFiles_RefusesWhatTheSpawnRefused)
{
	put_and_signal("squad.prefab.desc", prefab_with_children(R"({"__id":"00000000000000c1","name":"c1","components":{"body":"memory://t/robot.prefab.desc"},
		"overrides":[{"target":[],"op":"add_node","value":{"__id":"00000000000000e1","name":"x","components":{"ref":"memory://t/squad.prefab.desc"}}}]})"));
	const live_level level = spawn_level(on_c1(R"("component":"stat","path":"","value":{"hp":5})") + ","
		+ R"({"target":["00000000000000c1"],"op":"add_node","value":{"__id":"00000000000000e2","name":"y","components":{"ref":"memory://t/squad.prefab.desc"}}})");
	const auto check = [&] {
		const entt::entity c1 = level.c1(reg);
		const entt::entity x = child_named(reg, c1, "x");
		const entt::entity y = child_named(reg, c1, "y");
		BOOST_REQUIRE((reg.valid(x) && reg.valid(y)));
		BOOST_TEST(child_names(reg, x).empty());
		BOOST_TEST((child_names(reg, y) == std::vector<std::string>{ "c1" }));
		BOOST_TEST(stat(c1).hp == 5);
		BOOST_TEST((reg.get<scn::prefab_instance>(c1).content_of == tag_of("squad.prefab.desc")));
	};
	check();
	reload("robot.prefab.desc", R"({"__type":"prefab_desc","__version":3,"components":{"stat":{"__type":"stat_desc","hp":11,"label":"v2"}}})");
	check();
	BOOST_TEST(stat(level.c1(reg)).label == "v2");
}

// A level that was never saved has no file.
BOOST_AUTO_TEST_CASE(AReloadInALevelWithoutAFile_KeepsTheInstanceARecordOfItAdded)
{
	const live_level level = spawn_level(R"({"target":["00000000000000c1","00000000000000a1"],"op":"add_node","value":
		{"__id":"00000000000000a7","name":"hand","components":{"held":"memory://t/robot.prefab.desc"}}})", false);
	const auto held = [&] { return child_names(reg, child_named(reg, child_named(reg, level.c1(reg), "arm"), "hand")); };
	BOOST_TEST((held() == std::vector<std::string>{ "arm" }));
	reload("robot.prefab.desc", ROBOT_PREFAB);
	BOOST_TEST((held() == std::vector<std::string>{ "arm" }));
}

BOOST_AUTO_TEST_CASE(ALayerWithTheTypeOfTheComponent_IsNotStale)
{
	put("robot.prefab.desc", R"({"__type":"prefab_desc","__version":3,"components":{"light":{"__type":"directional_light_desc"}},
		"children":[{"__id":"00000000000000a1","name":"arm","components":{"light":{"__type":"directional_light_desc"}}}]})");
	const std::string value = R"("component":"light","path":"","value":{"__type":"directional_light_desc","shadow_distance":60})";
	BOOST_TEST(stale(on_c1(value)).empty());
	BOOST_TEST(stale(R"({"target":["00000000000000c1","00000000000000a1"],)" + value + "}").empty());

	const log_count warnings(engine::log_level::warn, "has no such field any more");
	spawn_c1(on_c1(value));
	BOOST_TEST(warnings.count() == 0u);

	const auto wrong = stale(on_c1(R"("component":"light","path":"","value":{"__type":"directional_light_desc","no_such_field":60})"));
	BOOST_TEST(wrong.size() == 1u);
}

// The steps move the fields of such a value; its type stays with it.
BOOST_AUTO_TEST_CASE(ALayerOfAnOlderVersionWithTheTypeOfTheComponent_FollowsTheSteps)
{
	descs->register_migration("stat_desc", 1, [](boost::json::object& o) {
		if (const auto it = o.find("health"); it != o.end()) {
			boost::json::value moved = it->value();
			o.erase(it);
			o["hp"] = std::move(moved);
		}
	});
	const std::string records = on_c1(R"("component":"stat","path":"","version":1,"value":{"__type":"stat_desc","health":5})");
	const auto& got = stat(spawn_c1(records));
	BOOST_TEST(got.hp == 5);
	BOOST_TEST(got.label == "robot");
	BOOST_TEST(stale(records).empty());
}

BOOST_AUTO_TEST_CASE(RecordsBeforeAndAfterARemove_AreAppliedInTheirOrder)
{
	const auto& got = stat(spawn_c1(on_c1(R"("component":"stat","path":"","value":{"hp":5})") + "," + on_c1(R"("component":"stat","path":"/label","value":"x")")
		+ "," + on_c1(R"("op":"remove","component":"stat")") + "," + on_c1(R"("component":"stat","path":"","value":{"__type":"stat_desc","hp":7})")));
	BOOST_TEST(got.hp == 7);
	BOOST_TEST(got.label == "default");
	BOOST_TEST(got.limit_max == 0);
}

BOOST_AUTO_TEST_CASE(RecordsOfTheFileInBetweenAndOfTheOuterOne_AreBothApplied_TheOuterLast)
{
	put("army.prefab.desc", prefab_with_children(R"({"__id":"00000000000000d1","name":"s1","components":{"ref":"memory://t/squad.prefab.desc"},
		"overrides":[)" + on_c1(R"("component":"stat","path":"","value":{"hp":20,"label":"army"})") + "]}"));
	const auto level = parse(instance_of("army.prefab.desc",
		R"({"target":["00000000000000d1","00000000000000c1"],"component":"stat","path":"","value":{"hp":30}})").c_str());
	root = reg.create();
	assemble_prefab_node(*assembler, reg, root, level.get_root());
	const entt::entity s1 = child_named(reg, root, "s1");
	BOOST_REQUIRE(reg.valid(s1));
	const auto& got = stat(child_named(reg, s1, "c1"));
	BOOST_TEST(got.hp == 30);
	BOOST_TEST(got.label == "army");
	BOOST_TEST(got.limit_max == 9);
}

BOOST_AUTO_TEST_CASE(AWholeComponentFromAFile_ReplacesWhatEarlierRecordsChanged_NotLaterOnes)
{
	put("gold.stat.desc", R"({"__type":"stat_desc","hp":50,"label":"gold"})");
	const std::string whole = R"({"target":[],"op":"add_node","value":{"__id":"00000000000000c1","components":{
		"stat":{"__type":"stat_desc","__parent":"memory://t/gold.stat.desc"}}}})";
	const std::string partial = on_c1(R"("component":"stat","path":"","value":{"hp":5})");

	BOOST_TEST(stat(spawn_c1(partial + "," + whole)).hp == 50);
	const auto& later = stat(spawn_c1(whole + "," + partial));
	BOOST_TEST(later.hp == 5);
	BOOST_TEST(later.label == "gold");
}

BOOST_AUTO_TEST_CASE(AReloadOfThePrefabInBetween_KeepsTheTransformTheOuterFileGives)
{
	const auto level = put("level.prefab.desc", prefab_with_children(R"({"__id":"00000000000000f1","name":"n","components":{"ref":"memory://t/squad.prefab.desc"},
		"overrides":[)" + on_c1(R"("component":"transform","path":"","value":{"position":[7,0,0]})") + "]}"));
	const auto desc = load<scn::prefab_desc>(level);
	BOOST_REQUIRE(desc);
	root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *desc, "level", level);

	const auto squad = put("squad.prefab.desc", R"({"__type":"prefab_desc","__version":3,"children":[
		{"__id":"00000000000000c1","name":"c1","components":{"body":"memory://t/robot.prefab.desc"}},{"__id":"00000000000000c2","name":"c2"}]})");
	rs->signal_changed(squad);
	pump();
	scn::trigger_hot_reload(*assembler, reg, require_loaded<desc::desc_base>(squad));

	const entt::entity n = child_named(reg, root, "n");
	BOOST_REQUIRE(reg.valid(n));
	BOOST_TEST(reg.valid(child_named(reg, n, "c2")));
	const entt::entity c1 = child_named(reg, n, "c1");
	BOOST_REQUIRE(reg.valid(c1));
	BOOST_TEST((translation_of(reg, c1) == glm::vec3{ 7, 0, 0 }));
	BOOST_TEST(scale_x_of(reg, c1) == 2.0f, boost::test_tools::tolerance(1e-5f));
}

BOOST_AUTO_TEST_SUITE_END()

// ---------------------------------------------------------------- a world built with its file open (#1039)

// The editor builds a world from its tag-less copy with the world's file open, as a level load does: a record of the world
// that instantiates the prefab its instance node instantiates is the world's content and expands.
BOOST_AUTO_TEST_CASE(SpawnWorld_WithTheWorldsFile_ExpandsARecordThatInstantiatesTheNodesPrefabAgain_WithoutItRefusesIt)
{
	put("leaf.prefab.desc", prefab_with_children(R"({"name":"tip"})"));
	const auto world_tag = put("grown.world.desc",
		R"({"__type":"world_desc","__version":5,"name":"w","systems":[],"children":[)"
		R"({"__id":"00000000000000c1","name":"n","components":{"ref":"memory://t/leaf.prefab.desc"},"overrides":[{"target":[],"op":"add_node","value":)"
		R"({"__id":"00000000000000e1","name":"added","components":{"ref":"memory://t/leaf.prefab.desc"}}}]}]})");
	auto world = load<scn::world_desc>(world_tag);
	BOOST_REQUIRE(world);
	const scn::world_desc copy = *world; // what the editor holds

	entt::registry reg;
	const auto root = reg.create();
	scn::spawn_world(*assembler, reg, root, copy, "w", world_tag);
	// No instance of the file: a hot reload of it does not rebuild the world.
	BOOST_TEST(!reg.all_of<scn::prefab_instance>(root));
	const auto n = child_named(reg, root, "n");
	BOOST_REQUIRE(reg.valid(n));
	BOOST_TEST(reg.get<scn::prefab_instance>(n).content_of == world_tag);
	const auto added = child_named(reg, n, "added");
	BOOST_REQUIRE(reg.valid(added));
	BOOST_TEST((child_names(reg, added) == std::vector<std::string>{ "tip" }));
	BOOST_REQUIRE(reg.all_of<scn::prefab_instance>(added));
	BOOST_TEST(reg.get<scn::prefab_instance>(added).content_of == world_tag);

	put("grown.world.desc", R"({"__type":"world_desc","__version":5,"name":"w","systems":[]})");
	rs->signal_changed(world_tag);
	pump();
	scn::trigger_hot_reload(*assembler, reg, require_loaded<desc::desc_base>(world_tag));
	BOOST_TEST((child_named(reg, root, "n") == n));
	BOOST_TEST((child_named(reg, n, "added") == added));

	const log_count refusals(engine::log_level::warn, "refers to itself");
	entt::registry plain;
	const auto plain_root = plain.create();
	scn::spawn_world(*assembler, plain, plain_root, copy, "w", res::tag{});
	BOOST_TEST(!plain.all_of<scn::prefab_instance>(plain_root));
	const auto plain_n = child_named(plain, plain_root, "n");
	BOOST_REQUIRE(plain.valid(plain_n));
	const auto refused = child_named(plain, plain_n, "added");
	BOOST_REQUIRE(plain.valid(refused));
	BOOST_TEST(child_names(plain, refused).empty());
	BOOST_TEST(refusals.count() > 0u);
}

// A world desc that carries its file as its own tag (the cache's) is built as a level load builds it, not refused as
// a reference to itself.
BOOST_AUTO_TEST_CASE(SpawnWorld_OfADescWhoseOwnTagIsTheFile_BuildsItAsALevelLoadDoes)
{
	put("leaf.prefab.desc", prefab_with_children(R"({"name":"tip"})"));
	const auto world_tag = put("tagged.world.desc",
		R"({"__type":"world_desc","__version":5,"name":"w","systems":[],"children":[)"
		R"({"__id":"00000000000000c1","name":"n","components":{"ref":"memory://t/leaf.prefab.desc"}}]})");
	auto world = load<scn::world_desc>(world_tag);
	BOOST_REQUIRE(world);
	BOOST_REQUIRE(world->get_tag() == world_tag);

	const log_count refusals(engine::log_level::error, "instantiates itself");
	entt::registry reg;
	const auto root = reg.create();
	scn::spawn_world(*assembler, reg, root, *world, "w", world_tag);
	const auto n = child_named(reg, root, "n");
	BOOST_REQUIRE(reg.valid(n));
	BOOST_TEST((child_names(reg, n) == std::vector<std::string>{ "tip" }));
	BOOST_TEST(refusals.count() == 0u);
}

// #1031: a project that raises prefab_limits.nesting_depth gets one level more; the refusal names the setting.
BOOST_AUTO_TEST_CASE(ARaisedNestingDepth_BuildsOneLevelMore_AndTheRefusalNamesTheSetting)
{
	scn::spawn_limits raised;
	raised.nesting_depth = scn::spawn_limits{}.nesting_depth + 1;
	const int k_last = static_cast<int>(raised.nesting_depth) + 1;
	put("raised" + std::to_string(k_last) + ".prefab.desc", prefab_with_children(R"({"name":"end"})"));
	for (int level = k_last - 1; level >= 0; --level) {
		put("raised" + std::to_string(level) + ".prefab.desc",
			prefab_with_children(instance_child("next", "raised" + std::to_string(level + 1) + ".prefab.desc")));
	}
	const auto tag = tag_of("raised0.prefab.desc");
	auto top = load<scn::prefab_desc>(tag);
	BOOST_REQUIRE(top);

	const spawn_limits_scope limits(raised);
	const log_count refusals(engine::log_level::error, "project setting prefab_limits.nesting_depth");
	entt::registry reg;
	auto root = reg.create();
	scn::assemble_prefab(*assembler, reg, root, *top, "raised", tag);

	entt::entity at = root;
	for (int level = 1; level < k_last; ++level) {
		BOOST_TEST_CONTEXT("level " << level) {
			at = child_named(reg, at, "next");
			BOOST_REQUIRE(reg.valid(at));
			BOOST_REQUIRE(reg.all_of<scn::prefab_instance>(at));
		}
	}
	const auto refused = child_named(reg, at, "next");
	BOOST_REQUIRE(reg.valid(refused));
	BOOST_TEST(!reg.all_of<scn::prefab_instance>(refused));
	BOOST_TEST(refusals.count() > 0u);
}

BOOST_AUTO_TEST_CASE(TheSpawnLimitsAreTheOpenProjects_TheDefaultsWithoutOne)
{
	const ds::app_data_storage none;
	BOOST_TEST(scn::project_spawn_limits(none).nesting_depth == scn::spawn_limits{}.nesting_depth);
	BOOST_TEST(scn::project_spawn_limits(none).nodes_per_spawn == scn::spawn_limits{}.nodes_per_spawn);

	prj::project_context project;
	project.prefab_limits.nesting_depth = 20;
	project.prefab_limits.nodes_per_spawn = 5'000;
	ds::app_data_storage store;
	store.construct<prj::project_context>(std::move(project));
	const scn::spawn_limits limits = scn::project_spawn_limits(store);
	BOOST_TEST(limits.nesting_depth == 20u);
	BOOST_TEST(limits.nodes_per_spawn == 5'000u);
}

// ---------------------------------------------------------------- a parent found by its path follows its guid (#1700)

namespace
{

// An index whose one file can be changed between batches (the asset index answers from a snapshot, so a test changes it and
// then calls set_asset_index or apply_asset_batch, as the editor's link does).
class settable_index final : public res::asset_index
{
public:
	void hold(res::tag file, const res::asset_id& id)
	{
		m_file = std::move(file);
		m_id = id;
	}

	std::optional<res::asset_id> id_of(const res::tag& tag) const override
	{
		return m_file && tag == *m_file ? m_id : std::nullopt;
	}
	std::optional<res::tag> path_of(const res::asset_id& id) const override
	{
		return m_id && id == *m_id ? m_file : std::nullopt;
	}

private:
	std::optional<res::tag> m_file;
	std::optional<res::asset_id> m_id;
};

constexpr res::asset_id k_unbound_guid{ 0x6f1c0b5200004000ull, 0x8000000000001700ull };
constexpr res::asset_id k_other_guid{ 0x6f1c0b5200004000ull, 0x8000000000001701ull };

}

// The index learns the guid after the child loaded by the path: the child loads again and follows the guid. By
// set_asset_index and by apply_asset_batch.
BOOST_AUTO_TEST_CASE(AParentFoundByItsPath_FollowsItsGuid_WhenTheIndexLaterPutsTheGuidOnAnotherFile)
{
	put("by_path.prefab.desc", prefab_with_children(R"({"name":"from_path"})"));
	const auto by_guid = put("by_guid.prefab.desc", prefab_with_children(R"({"name":"from_guid"})"));
	const auto child = put("later.prefab.desc",
		R"({"__type":"prefab_desc","__version":5,"__layer":2,)" + parent_by_guid(k_unbound_guid, "by_path.prefab.desc") + "}");

	for (const bool by_batch : { false, true }) {
		BOOST_TEST_CONTEXT(std::string(by_batch ? "apply_asset_batch" : "set_asset_index")) {
			rs->set_asset_index(nullptr);
			put("later.prefab.desc",
				R"({"__type":"prefab_desc","__version":5,"__layer":2,)" + parent_by_guid(k_unbound_guid, "by_path.prefab.desc") + "}");
			auto index = std::make_shared<settable_index>();
			if (by_batch) {
				index->hold(tag_of("elsewhere.prefab.desc"), k_other_guid);
				rs->set_asset_index(index);
			}
			auto first = require_loaded<desc::desc_base>(child);
			BOOST_REQUIRE(first.is_ready());
			BOOST_TEST(dynamic_cast<const scn::prefab_desc&>(*first.get()).get_parent() == tag_of("by_path.prefab.desc"));
			BOOST_TEST(rs->unbound_reference_count() == 1u);

			index->hold(by_guid, k_unbound_guid);
			if (by_batch) {
				rs->apply_asset_batch(0, {});
			} else {
				rs->set_asset_index(index);
			}
			pump();
			BOOST_TEST(rs->unbound_reference_count() == 0u);
			auto second = require_loaded<desc::desc_base>(child);
			BOOST_REQUIRE(second.is_ready());
			BOOST_TEST(second.get() != first.get(), "the child was loaded again");
			const auto& follows = dynamic_cast<const scn::prefab_desc&>(*second.get());
			BOOST_TEST(follows.get_parent() == by_guid);
			BOOST_REQUIRE(follows.get_root().children.size() == 1u);
			BOOST_TEST(follows.get_root().children[0].name == "from_guid");

			// One change of the index loads the child once: the next batch finds nothing to do.
			rs->apply_asset_batch(0, {});
			pump();
			BOOST_TEST(require_loaded<desc::desc_base>(child).get() == second.get());
			rs->set_asset_index(nullptr);
		}
	}
}

// The guid lands on the very file the child reads, or on none yet: nothing loads again; once it names another file, it does.
BOOST_AUTO_TEST_CASE(AnIndexThatLearnsTheGuidOnTheFileInUse_OrNotYet_ReloadsNothing)
{
	const auto by_path = put("in_use.prefab.desc", prefab_with_children(R"({"name":"from_path"})"));
	const auto moved = put("moved_to.prefab.desc", prefab_with_children(R"({"name":"from_guid"})"));
	const auto child = put("waits.prefab.desc",
		R"({"__type":"prefab_desc","__version":5,"__layer":2,)" + parent_by_guid(k_unbound_guid, "in_use.prefab.desc") + "}");
	auto index = std::make_shared<settable_index>();
	index->hold(tag_of("elsewhere.prefab.desc"), k_other_guid);
	rs->set_asset_index(index);
	auto first = require_loaded<desc::desc_base>(child);
	BOOST_REQUIRE(first.is_ready());
	BOOST_TEST(rs->unbound_reference_count() == 1u);

	rs->apply_asset_batch(0, {});
	pump();
	BOOST_TEST(rs->unbound_reference_count() == 1u, "no file holds the guid yet: still waiting");
	BOOST_TEST(require_loaded<desc::desc_base>(child).get() == first.get());

	index->hold(by_path, k_unbound_guid);
	rs->apply_asset_batch(0, {});
	pump();
	BOOST_TEST(rs->unbound_reference_count() == 0u, "the guid is on the file it reads: nothing more to wait for");
	BOOST_TEST(require_loaded<desc::desc_base>(child).get() == first.get(), "and nothing loads again");

	index->hold(moved, k_unbound_guid);
	rs->apply_asset_batch(0, {});
	pump();
	BOOST_TEST(require_loaded<desc::desc_base>(child).get() == first.get(), "an entry that was dropped is not looked at again");
	rs->set_asset_index(nullptr);
}

// What an owner read by a path is forgotten with the owner: an eviction, a released load. An index that then puts the guid on
// another file reloads none of them (a watcher of the owner sees it), so the entry is gone, not only uncounted. A failed
// load keeps its entry (#1709).
BOOST_AUTO_TEST_CASE(WhatAChildReadByAPath_IsForgotten_WhenItIsEvictedOrReleased_AndKeptWhenItFails)
{
	put("held.prefab.desc", prefab_with_children(R"({"name":"from_path"})"));
	const auto moved = put("forgot_moved.prefab.desc", prefab_with_children(R"({"name":"from_guid"})"));
	const auto child = put("forgets.prefab.desc",
		R"({"__type":"prefab_desc","__version":5,"__layer":2,)" + parent_by_guid(k_unbound_guid, "held.prefab.desc") + "}");
	int reloads = 0;
	int token = 0;
	rs->watch(child, &token, [&reloads](const res::tag&) { ++reloads; });
	{
		auto handle = require_loaded<desc::desc_base>(child);
		BOOST_REQUIRE(handle.is_ready());
		BOOST_TEST(rs->unbound_reference_count() == 1u);
		rs->signal_changed(child);
		pump();
		BOOST_TEST(rs->unbound_reference_count() == 0u, "evicted");
		BOOST_TEST(reloads == 1);
	}
	{
		auto handle = require_loaded<desc::desc_base>(child);
		BOOST_REQUIRE(handle.is_ready());
		BOOST_TEST(rs->unbound_reference_count() == 1u);
	}
	pump();
	BOOST_TEST(rs->unbound_reference_count() == 0u, "released");

	auto index = std::make_shared<settable_index>();
	index->hold(moved, k_unbound_guid);
	rs->set_asset_index(index);
	pump();
	BOOST_TEST(reloads == 1, "the released child is not signalled: its entry went with it");
	rs->set_asset_index(nullptr);

	// A child that fails keeps its entry like the sibling that loaded: two entries.
	const auto sibling = put("sibling.prefab.desc",
		R"({"__type":"prefab_desc","__version":5,"__layer":2,)" + parent_by_guid(k_unbound_guid, "held.prefab.desc") + "}");
	auto kept = require_loaded<desc::desc_base>(sibling);
	BOOST_REQUIRE(kept.is_ready());
	BOOST_TEST(rs->unbound_reference_count() == 1u);
	const auto failing = put("fails.prefab.desc",
		R"({"__type":"prefab_desc","__version":5,"__layer":2,)" + parent_by_guid(k_unbound_guid, "no_such.prefab.desc") + "}");
	auto failed = require_loaded<desc::desc_base>(failing);
	BOOST_TEST(failed.has_error());
	BOOST_TEST(rs->unbound_reference_count() == 2u, "a failed load keeps its entry: the guid may be what it failed on (#1709)");
}

// An owner that loads again for another reason has one entry again, not two, and the index's change then loads it once.
BOOST_AUTO_TEST_CASE(AChildLoadedAgainForAnotherReason_HasOneEntry_AndTheIndexReloadsItOnce)
{
	put("again_path.prefab.desc", prefab_with_children(R"({"name":"from_path"})"));
	const auto moved = put("again_guid.prefab.desc", prefab_with_children(R"({"name":"from_guid"})"));
	const auto child = put("again.prefab.desc",
		R"({"__type":"prefab_desc","__version":5,"__layer":2,)" + parent_by_guid(k_unbound_guid, "again_path.prefab.desc") + "}");
	int reloads = 0;
	int token = 0;
	rs->watch(child, &token, [&reloads](const res::tag&) { ++reloads; });
	auto first = require_loaded<desc::desc_base>(child);
	BOOST_REQUIRE(first.is_ready());
	BOOST_TEST(rs->unbound_reference_count() == 1u);
	rs->signal_changed(child);
	pump();
	BOOST_TEST(reloads == 1);
	auto second = require_loaded<desc::desc_base>(child);
	BOOST_REQUIRE(second.is_ready());
	BOOST_TEST(rs->unbound_reference_count() == 1u, "one entry: the block that was evicted took its own");

	auto index = std::make_shared<settable_index>();
	index->hold(moved, k_unbound_guid);
	rs->set_asset_index(index);
	pump();
	BOOST_TEST(reloads == 2, "one reload for the change of the index");
	auto third = require_loaded<desc::desc_base>(child);
	BOOST_REQUIRE(third.is_ready());
	BOOST_TEST(dynamic_cast<const scn::prefab_desc&>(*third.get()).get_parent() == moved);
	BOOST_TEST(rs->unbound_reference_count() == 0u);
	rs->apply_asset_batch(0, {});
	pump();
	BOOST_TEST(reloads == 2, "and the next change finds nothing to do");
	rs->set_asset_index(nullptr);
}

// An owner that failed on a guid no file held (#1709) loads when the index gives the guid a file: a parent named by guid and a
// path that is not there, and by a guid alone.
BOOST_AUTO_TEST_CASE(AChildThatFailedOnAGuidNoFileHeld_LoadsWhenTheIndexGivesTheGuidAFile)
{
	const auto by_guid = put("failed_guid.prefab.desc", prefab_with_children(R"({"name":"from_guid"})"));
	const auto with_path = put("failed_path.prefab.desc",
		R"({"__type":"prefab_desc","__version":5,"__layer":2,)" + parent_by_guid(k_unbound_guid, "no_such_path.prefab.desc") + "}");
	const auto guid_only = put("failed_only.prefab.desc",
		R"({"__type":"prefab_desc","__version":5,"__layer":2,"__parent":{"guid":")" + res::to_text(k_unbound_guid) + R"("}})");

	for (const bool by_batch : { false, true }) {
		for (const res::tag& child : { with_path, guid_only }) {
			BOOST_TEST_CONTEXT(std::string(by_batch ? "apply_asset_batch " : "set_asset_index ") + std::string(child.view())) {
				rs->set_asset_index(nullptr);
				auto index = std::make_shared<settable_index>();
				if (by_batch) {
					index->hold(tag_of("elsewhere.prefab.desc"), k_other_guid);
					rs->set_asset_index(index);
				}
				auto failed = require_loaded<desc::desc_base>(child);
				BOOST_TEST(failed.has_error());
				BOOST_TEST(rs->unbound_reference_count() == 1u);

				index->hold(by_guid, k_unbound_guid);
				if (by_batch) {
					rs->apply_asset_batch(0, {});
				} else {
					rs->set_asset_index(index);
				}
				pump();
				BOOST_TEST(rs->unbound_reference_count() == 0u);
				auto loaded = require_loaded<desc::desc_base>(child);
				BOOST_REQUIRE(loaded.is_ready());
				BOOST_TEST(dynamic_cast<const scn::prefab_desc&>(*loaded.get()).get_parent() == by_guid);
				rs->set_asset_index(nullptr);
			}
		}
	}
}

// The guid lands on the very path the failed owner read (a file that is not there): the owner is tried again once, since the file
// may be what it was missing. A failed owner that nobody holds any more is not: its entry goes with it.
BOOST_AUTO_TEST_CASE(AFailedChild_IsTriedAgainOnTheFileItReads_AndNotOnceItIsReleased)
{
	const auto missing = tag_of("lands_here.prefab.desc");
	const auto child = put("lands.prefab.desc",
		R"({"__type":"prefab_desc","__version":5,"__layer":2,)" + parent_by_guid(k_unbound_guid, "lands_here.prefab.desc") + "}");
	int reloads = 0;
	int token = 0;
	rs->watch(child, &token, [&reloads](const res::tag&) { ++reloads; });
	rs->set_asset_index(nullptr);
	auto failed = require_loaded<desc::desc_base>(child);
	BOOST_TEST(failed.has_error());
	BOOST_TEST(rs->unbound_reference_count() == 1u);

	auto index = std::make_shared<settable_index>();
	index->hold(missing, k_unbound_guid);
	rs->set_asset_index(index);
	pump();
	BOOST_TEST(reloads == 1, "tried again although the guid is on the path it read");
	BOOST_TEST(rs->unbound_reference_count() == 0u);
	rs->apply_asset_batch(0, {});
	pump();
	BOOST_TEST(reloads == 1, "and once only: the failed owner is still held, its entry went with the reload");
	rs->set_asset_index(nullptr);

	// Released: the entry did not keep the failed block alive, and nothing is signalled for it.
	const auto released = put("lands_released.prefab.desc",
		R"({"__type":"prefab_desc","__version":5,"__layer":2,)" + parent_by_guid(k_other_guid, "never_there.prefab.desc") + "}");
	int released_reloads = 0;
	int released_token = 0;
	rs->watch(released, &released_token, [&released_reloads](const res::tag&) { ++released_reloads; });
	{
		auto handle = require_loaded<desc::desc_base>(released);
		BOOST_TEST(handle.has_error());
		BOOST_TEST(rs->unbound_reference_count() == 1u);
	}
	pump();
	BOOST_TEST(rs->unbound_reference_count() == 0u, "released with its handle");
	auto later = std::make_shared<settable_index>();
	later->hold(missing, k_other_guid);
	rs->set_asset_index(later);
	pump();
	BOOST_TEST(released_reloads == 0, "its entry went with it");
	rs->set_asset_index(nullptr);
}

// The guid lands on the path the child reads while the child is still loading (its parent is slow): the note is not taken as
// right and dropped, since the parent may still fail; the child that then fails is reloaded by the next change (#1716 review).
BOOST_AUTO_TEST_CASE(AGuidThatLandsOnThePathWhileTheChildStillLoads_KeepsItsNote_IfTheParentThenFails)
{
	const auto parent = tag_of("slow_parent.prefab.desc");
	const auto child = put("slow_child.prefab.desc",
		R"({"__type":"prefab_desc","__version":5,"__layer":2,)" + parent_by_guid(k_unbound_guid, "slow_parent.prefab.desc") + "}");
	int reloads = 0;
	int token = 0;
	rs->watch(child, &token, [&reloads](const res::tag&) { ++reloads; });
	rs->set_asset_index(nullptr);
	ram->hold(parent);
	auto handle = rs->require<desc::desc_base>(child);
	pump();
	BOOST_TEST(!handle.is_ready());
	BOOST_TEST(!handle.has_error());
	BOOST_TEST(rs->unbound_reference_count() == 1u);

	auto index = std::make_shared<settable_index>();
	index->hold(parent, k_unbound_guid);
	rs->set_asset_index(index);
	pump();
	BOOST_TEST(rs->unbound_reference_count() == 1u, "still loading: the note stays");
	BOOST_TEST(reloads == 0);

	ram->release(parent);
	pump();
	BOOST_TEST(handle.has_error());
	BOOST_TEST(rs->unbound_reference_count() == 1u);
	rs->apply_asset_batch(0, {});
	pump();
	BOOST_TEST(reloads == 1, "the failed child is reloaded by the next change");
	BOOST_TEST(rs->unbound_reference_count() == 0u);
	rs->apply_asset_batch(0, {});
	pump();
	BOOST_TEST(reloads == 1);
	rs->set_asset_index(nullptr);
}

// A desc field read by a path follows its guid the same way.
BOOST_AUTO_TEST_CASE(AWorldFoundByItsPath_FollowsItsGuid_WhenTheIndexLaterPutsTheGuidOnAnotherFile)
{
	put("old.world.desc", R"({"__type":"world_desc","__version":3,"name":"old","systems":[],"children":[]})");
	const auto moved = put("new.world.desc", R"({"__type":"world_desc","__version":3,"name":"new","systems":[],"children":[]})");
	const auto level = put("worlds.level.desc", R"({"__type":"level_desc","name":"lv","worlds":[
		{"guid":")" + res::to_text(k_unbound_guid) + R"(","path":"memory://t/old.world.desc"}]})");
	rs->set_asset_index(nullptr);
	auto first = require_loaded<desc::desc_base>(level);
	BOOST_REQUIRE(first.is_ready());
	BOOST_REQUIRE(dynamic_cast<const scn::level_desc&>(*first.get()).get_worlds().size() == 1u);
	BOOST_TEST(dynamic_cast<const scn::level_desc&>(*first.get()).get_worlds()[0].get_tag() == tag_of("old.world.desc"));

	auto index = std::make_shared<settable_index>();
	index->hold(moved, k_unbound_guid);
	rs->set_asset_index(index);
	pump();
	auto second = require_loaded<desc::desc_base>(level);
	BOOST_REQUIRE(second.is_ready());
	BOOST_TEST(second.get() != first.get());
	const auto& worlds = dynamic_cast<const scn::level_desc&>(*second.get()).get_worlds();
	BOOST_REQUIRE(worlds.size() == 1u);
	BOOST_TEST(worlds[0].get_tag() == moved);
	rs->set_asset_index(nullptr);
}

BOOST_AUTO_TEST_SUITE_END()
