#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "edt_asset_references.h"
#include <snk/desc/desc_describe.h>
#include <snk/desc/desc_describe_ops.h>
#include <snk/desc/desc_schema.h>
#include <snk/desc/desc_schema_desc.h>
#include <snk/desc/desc_system.h>
#include <snk/model_codec/res_asset_id.h>
#include <snk/model_codec/res_tag.h>
#include <boost/describe.hpp>
#include <boost/json.hpp>
#include <algorithm>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The direct references of a desc file (#774, EPIC-57 section 6.3): what the asset database reads from it, and what the
// schema says each one is.
namespace {

namespace json = boost::json;

// A map of tags: a map field needs a C++ type.
class reference_table_desc : public desc::schema_desc<reference_table_desc>
{
public:
	static constexpr std::string_view __type = "refs.table";

	std::map<std::string, res::tag> named;

	BOOST_DESCRIBE_CLASS(reference_table_desc, (), (named), (), ())
};

constexpr std::string_view k_guid = "3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f";

// A level as the editor writes it, with every place a reference can stand and some that are no reference.
const char* const k_level = R"({
	"__type": "level_desc",
	"note": "https://example.com/page",
	"scratch": "memory://generated/mesh",
	"a/b~c": "res://escaped.png",
	"settings": { "components": { "x": "res://not_a_component.desc" } },
	"plain": "textures/a.png",
	"vertices": [0.0, 1.0, 2.0],
	"worlds": [ {
		"__type": "world_desc", "name": "w",
		"children": [ {
			"__id": "00000000000000a1",
			"components": {
				"sky": "res://sky.desc",
				"mesh": { "__type": "mesh_node_desc", "geometry": "res://g.desc",
				          "material": { "guid": "3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f", "path": "res://m.desc" } },
				"inst": { "__type": "prefab_desc", "__parent": "res://rig.prefab.desc" },
				"table": { "__type": "refs.table", "named": { "a": "res://a.png", "b": { "guid": "3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f" } } },
				"probe": { "__type": "refs.probe", "list": [ "res://l0.png" ], "slot": { "image": "res://s.png" }, "tex": "res://alias.png",
				           "label": "res://label.png", "blob": { "deep": "engine://e.png" } },
				"mesh_node_desc": { "geometry": "res://untyped.desc" }
			},
			"overrides": [ { "target": [], "component": "mesh", "path": "/material", "value": "res://other.desc" } ]
		} ]
	} ]
})";

struct references_fixture : test_util::scene_env
{
	references_fixture()
	{
		descs->register_desc<reference_table_desc>("refs.table");
		BOOST_REQUIRE(descs->register_schema(desc::parse_type_schema(json::parse(R"({
			"name": "refs.slot", "kind": "struct", "fields": [ { "name": "image", "kind": "res_tag", "default": "" } ]
		})").as_object())));
		desc::schema_registry nested;
		nested.add(*descs->find_schema("refs.slot"));
		BOOST_REQUIRE(descs->register_schema(desc::parse_type_schema(json::parse(R"({
			"name": "refs.probe", "version": 1,
			"fields": [
				{ "name": "list", "kind": "array", "element": "res_tag" },
				{ "name": "slot", "kind": "structure", "ref_type": "refs.slot", "default": { "image": "" } },
				{ "name": "texture", "kind": "res_tag", "default": "", "read_aliases": ["/tex"] },
				{ "name": "label", "kind": "string", "default": "" },
				{ "name": "blob", "kind": "custom" }
			]
		})").as_object(), &nested)));
		references = edt::collect_raw_references(json::parse(k_level));
	}

	const edt::raw_reference* at(std::string_view pointer) const
	{
		const auto found = std::ranges::find_if(references, [pointer](const edt::raw_reference& r) { return r.json_pointer == pointer; });
		return found == references.end() ? nullptr : &*found;
	}

	std::optional<edt::usage_kind> kind_at(std::string_view pointer) const
	{
		const edt::raw_reference* found = at(pointer);
		BOOST_REQUIRE_MESSAGE(found, std::string(pointer));
		return edt::classify_reference(*found, descs.get());
	}

	std::vector<edt::raw_reference> references;
};

const std::string k_node = "/worlds/0/children/0";

}

BOOST_FIXTURE_TEST_SUITE(EdtAssetReferencesTests, references_fixture)

BOOST_AUTO_TEST_CASE(EveryPlaceOfAReference_IsCollectedWithItsPointerAndOwner)
{
	const edt::raw_reference* sky = at(k_node + "/components/sky");
	BOOST_REQUIRE(sky);
	BOOST_TEST(sky->path == "res://sky.desc");
	BOOST_TEST((sky->place == edt::reference_place::component));
	BOOST_TEST(sky->owner_type == "world_desc");
	BOOST_TEST(sky->owner_pointer == "/worlds/0");

	const edt::raw_reference* material = at(k_node + "/components/mesh/material");
	BOOST_REQUIRE(material);
	BOOST_TEST(material->path == "res://m.desc");
	BOOST_REQUIRE(material->guid.has_value());
	BOOST_TEST(res::to_text(*material->guid) == k_guid);
	BOOST_TEST(material->owner_type == "mesh_node_desc");
	BOOST_TEST(material->owner_pointer == k_node + "/components/mesh");

	const edt::raw_reference* parent = at(k_node + "/components/inst/__parent");
	BOOST_REQUIRE(parent);
	BOOST_TEST((parent->place == edt::reference_place::parent));
	BOOST_TEST(parent->path == "res://rig.prefab.desc");

	const edt::raw_reference* guid_only = at(k_node + "/components/table/named/b");
	BOOST_REQUIRE(guid_only);
	BOOST_TEST(guid_only->path.empty());
	BOOST_TEST(guid_only->guid.has_value());

	const edt::raw_reference* untyped = at(k_node + "/components/mesh_node_desc/geometry");
	BOOST_REQUIRE(untyped);
	BOOST_TEST(untyped->owner_type == "mesh_node_desc", "a component without __type is of the type its key names");
	BOOST_TEST(untyped->owner_pointer == k_node + "/components/mesh_node_desc");

	const edt::raw_reference* escaped = at("/a~1b~0c");
	BOOST_REQUIRE_MESSAGE(escaped, "'/' and '~' of a key are escaped in the pointer");
	BOOST_TEST(escaped->path == "res://escaped.png");

	const edt::raw_reference* not_component = at("/settings/components/x");
	BOOST_REQUIRE(not_component);
	BOOST_TEST((not_component->place == edt::reference_place::value), "\"components\" outside a prefab node is a plain key");

	BOOST_TEST(at("/note") == nullptr, "https:// names no file of the project");
	BOOST_TEST(at("/scratch") == nullptr, "nor does memory://");
	BOOST_TEST(at("/plain") == nullptr, "a string without a protocol is no reference");
	BOOST_TEST(at("/vertices/0") == nullptr);
	BOOST_TEST(references.size() == 15u);
}

BOOST_AUTO_TEST_CASE(TheSchemaOfTheOwner_SaysWhatEachReferenceIs)
{
	using kind = edt::usage_kind;
	BOOST_TEST((kind_at(k_node + "/components/sky") == kind::component));
	BOOST_TEST((kind_at(k_node + "/components/inst/__parent") == kind::parent));
	BOOST_TEST((kind_at(k_node + "/components/mesh/geometry") == kind::field));
	BOOST_TEST((kind_at(k_node + "/components/mesh/material") == kind::field), "a {guid, path} in a desc_ref field");
	BOOST_TEST((kind_at(k_node + "/components/table/named/a") == kind::field), "a map of tags");
	BOOST_TEST((kind_at(k_node + "/components/table/named/b") == kind::field));
	BOOST_TEST((kind_at(k_node + "/components/probe/list/0") == kind::field), "a list of tags");
	BOOST_TEST((kind_at(k_node + "/components/probe/slot/image") == kind::field), "a structure");
	BOOST_TEST((kind_at(k_node + "/components/probe/tex") == kind::field), "a read alias");
	BOOST_TEST((kind_at(k_node + "/components/probe/label") == kind::loose), "a string field is no reference field");
	BOOST_TEST((kind_at(k_node + "/components/probe/blob/deep") == kind::loose), "the value of a custom field");
	BOOST_TEST((kind_at(k_node + "/overrides/0/value") == kind::loose), "the record of a prefab instance");
	BOOST_TEST((kind_at(k_node + "/components/mesh_node_desc/geometry") == kind::field), "the schema of the component's key");
}

// #1525: the data of a timeline event is the person's own JSON (free_json): a res:// string in it, at any depth, is a usage
// of a field, so a rename rewrites it; its other text is no reference at all.
BOOST_AUTO_TEST_CASE(AResTagInTheDataOfATimelineEvent_IsAFieldUsage_ItsOtherTextNoReference)
{
	const desc::type_schema* marker = descs->find_schema("timeline_marker");
	BOOST_REQUIRE(marker);
	const auto data = std::ranges::find(marker->fields, std::string("data"), &desc::field_schema::name);
	BOOST_REQUIRE(data != marker->fields.end());
	BOOST_TEST(data->free_json);

	const std::vector<edt::raw_reference> found = edt::collect_raw_references(json::parse(R"({ "__type": "timeline_desc",
		"duration": 1.0, "events": [ { "time": 0.5, "name": "hit",
			"data": { "sound": "res://sfx/hit.wav", "name": "flip",
				"list": [ "plain", { "deep": "res://sfx/far.wav" } ],
				"mixed": [ 1, "res://sfx/mixed.wav" ] } } ] })"));
	BOOST_REQUIRE_EQUAL(found.size(), 3u);
	for (const edt::raw_reference& reference : found) {
		BOOST_TEST_CONTEXT(reference.json_pointer) {
			BOOST_TEST((edt::classify_reference(reference, descs.get()) == edt::usage_kind::field));
		}
	}
	BOOST_TEST(found[0].json_pointer == "/events/0/data/sound");
	BOOST_TEST(found[1].json_pointer == "/events/0/data/list/1/deep");
	BOOST_TEST(found[2].json_pointer == "/events/0/data/mixed/1", "a list of mixed values is looked at whole");
}

BOOST_AUTO_TEST_CASE(TheParentOfAnEmbeddedMaterial_InTheRecordOfAnInstance_IsAUsageOfThatFile)
{
	// EPIC-82 8.1 (#1403): `set /material` holds {__type, __version, __parent, ...}; rename and move must see the __parent.
	const std::vector<edt::raw_reference> found = edt::collect_raw_references(json::parse(R"({
		"__type": "level_desc",
		"worlds": [ { "__type": "world_desc", "children": [ {
			"__id": "00000000000000a1",
			"components": { "inst": { "__type": "prefab_desc", "__parent": "res://card.prefab.desc" } },
			"overrides": [ { "target": [], "component": "mesh_node_desc", "path": "/material", "version": 4,
				"value": { "__type": "material_desc", "__version": 2, "__parent": "res://mat/face.mat.desc", "defines": [ "FOIL" ] } } ]
		} ] } ]
	})"));
	const auto parent = std::ranges::find_if(found, [](const edt::raw_reference& r) { return r.json_pointer == "/worlds/0/children/0/overrides/0/value/__parent"; });
	BOOST_REQUIRE(parent != found.end());
	BOOST_TEST(parent->path == "res://mat/face.mat.desc");
	BOOST_TEST((parent->place == edt::reference_place::parent));
	BOOST_TEST((edt::classify_reference(*parent, descs.get()) == edt::usage_kind::parent));
}

BOOST_AUTO_TEST_CASE(ThePrefabRoot_HasComponentsToo)
{
	const std::vector<edt::raw_reference> found = edt::collect_raw_references(json::parse(R"({
		"__type": "prefab_desc",
		"components": { "sky": "res://sky.desc", "mesh_node_desc": { "geometry": "res://g.desc" } }
	})"));
	BOOST_REQUIRE(found.size() == 2u);
	const auto sky = std::ranges::find_if(found, [](const edt::raw_reference& r) { return r.json_pointer == "/components/sky"; });
	BOOST_REQUIRE(sky != found.end());
	BOOST_TEST((sky->place == edt::reference_place::component));
	const auto geometry = std::ranges::find_if(found, [](const edt::raw_reference& r) { return r.json_pointer == "/components/mesh_node_desc/geometry"; });
	BOOST_REQUIRE(geometry != found.end());
	BOOST_TEST(geometry->owner_type == "mesh_node_desc");
	BOOST_TEST((edt::classify_reference(*geometry, descs.get()) == edt::usage_kind::field));
}

BOOST_AUTO_TEST_CASE(AParentAndAComponentWrittenAsReferenceObjects_KeepTheirPlace)
{
	const std::vector<edt::raw_reference> found = edt::collect_raw_references(json::parse(R"({
		"__type": "prefab_desc",
		"__parent": { "guid": "3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f", "path": "res://base.prefab.desc" },
		"components": {
			"sky": { "guid": "3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f", "path": "res://sky.desc" },
			"fog": { "path": "res://fog.desc" },
			"inst": { "__type": "prefab_desc", "__parent": { "guid": "3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f" } }
		}
	})"));
	const auto found_at = [&found](std::string_view pointer) {
		const auto item = std::ranges::find_if(found, [pointer](const edt::raw_reference& r) { return r.json_pointer == pointer; });
		BOOST_REQUIRE_MESSAGE(item != found.end(), std::string(pointer));
		return *item;
	};
	BOOST_TEST(found.size() == 4u);

	const edt::raw_reference parent = found_at("/__parent");
	BOOST_TEST((parent.place == edt::reference_place::parent));
	BOOST_TEST(parent.path == "res://base.prefab.desc");
	// #964: the engine loads a file's own parent by its guid first, so the guid is kept for it.
	BOOST_REQUIRE(parent.guid.has_value());
	BOOST_TEST(res::to_text(*parent.guid) == "3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f");
	BOOST_TEST((edt::classify_reference(parent, descs.get()) == edt::usage_kind::parent));

	const edt::raw_reference sky = found_at("/components/sky");
	BOOST_TEST((sky.place == edt::reference_place::component));
	BOOST_TEST(sky.path == "res://sky.desc");
	BOOST_REQUIRE(sky.guid.has_value());
	BOOST_TEST(sky.owner_type == "prefab_desc");
	BOOST_TEST((edt::classify_reference(sky, descs.get()) == edt::usage_kind::component));

	const edt::raw_reference fog = found_at("/components/fog");
	BOOST_TEST((fog.place == edt::reference_place::component));
	BOOST_TEST(!fog.guid.has_value());

	const edt::raw_reference nested = found_at("/components/inst/__parent");
	BOOST_TEST((nested.place == edt::reference_place::parent));
	BOOST_TEST(nested.path.empty());
	BOOST_TEST(nested.guid.has_value());
}

// #1786: a texture two optionals deep (a look, and what it gives) is a usage of a field, so Used by, a rename and a delete see it.
BOOST_AUTO_TEST_CASE(TheTexturesOfTheLooksOfAUiStyle_AreFieldUsages)
{
	const std::vector<edt::raw_reference> found = edt::collect_raw_references(json::parse(R"({ "__type": "prefab_desc", "children": [ {
		"__id": "00000000000000a1", "components": { "style": { "__type": "ui_style_desc",
			"disabled": { "texture": "res://ui/off.txm.desc" }, "pressed": { "color": [1, 0, 0, 1], "texture": "res://ui/down.txm.desc" },
			"hovered": { "texture": { "guid": "3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f", "path": "res://ui/over.txm.desc" } },
			"focused": { "color": [1, 1, 0, 1] } } } } ] })"));
	const std::vector<std::string> expected{ "disabled", "pressed", "hovered" };
	BOOST_REQUIRE_EQUAL(found.size(), expected.size());
	for (std::size_t i = 0; i < expected.size(); ++i) {
		BOOST_TEST(found[i].json_pointer == "/children/0/components/style/" + expected[i] + "/texture");
		BOOST_TEST((edt::classify_reference(found[i], descs.get()) == edt::usage_kind::field), expected[i]);
	}
}

BOOST_AUTO_TEST_CASE(WithoutADescSystem_OnlyThePlaceSaysAnything)
{
	BOOST_TEST((edt::classify_reference(*at(k_node + "/components/mesh/geometry"), nullptr) == edt::usage_kind::loose));
	BOOST_TEST((edt::classify_reference(*at(k_node + "/components/sky"), nullptr) == edt::usage_kind::component));
}

BOOST_AUTO_TEST_SUITE_END()
