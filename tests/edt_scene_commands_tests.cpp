#include "edt_prefab_preview_kinds.hpp"
#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "edt_agent_policy.h"
#include "edt_link_follower.h"
#include "edt_override_edit.h"
#include "edt_scene_commands.h"
#include "edt_scene_document.h"
#include "edt_document_cast.h"
#include <snk/command/cmd_registry.h>
#include <snk/desc/desc_describe.h>
#include <snk/desc/desc_describe_ops.h>
#include <snk/desc/desc_json_ops.h>
#include <snk/desc/desc_node_id.h>
#include <snk/desc/desc_schema.h>
#include <snk/desc/desc_schema_desc.h>
#include <snk/editor/edt_document_manager.h>
#include <snk/editor/edt_editor_events.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/editor/edt_selection_service.h>
#include <snk/model_codec/res_asset_id.h>
#include <snk/resource/res_asset_index.h>
#include <snk/resource/res_system.h>
#include <snk/scene/level/scn_level_desc.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/scn_camera_component.hpp>
#include <boost/describe.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <glm/vec3.hpp>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The commands that change the scene (A5, #291): every edit one commit under the caller's origin, refs as in
// node.get, override records inside a prefab instance, stale and busy.

namespace {

namespace json = boost::json;
using prefab_node = scn::prefab_desc::prefab_node;

constexpr const char* WORLD = R"({
	"__type": "world_desc", "__version": 5, "name": "w0", "systems": [],
	"children": [
		{ "__id": "00000000000000a2", "name": "MainCamera",
		  "components": { "camera_desc": { "__type": "camera_desc", "__version": 2, "fov": 70.0 } } },
		{ "__id": "00000000000000a3", "name": "Crate",
		  "children": [ { "__id": "00000000000000b1", "name": "Lid" } ] },
		{ "__id": "00000000000000a4", "name": "Crate2" }
	]
})";

constexpr const char* PREFAB = R"({
	"__type": "prefab_desc", "__version": 5,
	"children": [
		{ "__id": "00000000000000c1", "name": "eye", "components": {
			"camera_desc": { "__type": "camera_desc", "__version": 2, "fov": 40.0 },
			"material": { "__type": "material_desc", "__version": 1 },
			"mesh": { "__type": "mesh_node_desc", "vx_end": 3, "ind_end": 3 } } }
	]
})";

constexpr const char* WORLD_1 = R"({
	"__type": "world_desc", "__version": 5, "name": "w1", "systems": [],
	"children": [
		{ "__id": "00000000000000e1", "name": "Inst",
		  "components": { "inst": { "__type": "prefab_desc", "__parent": "memory://t/rig.prefab.desc" } } },
		{ "__id": "00000000000000e2", "name": "Other" },
		{ "__id": "00000000000000e3", "name": "Lens", "components": { "lens": "memory://t/lens.desc" } }
	]
})";

constexpr const char* LENS = R"({ "__type": "camera_desc", "fov": 30.0 })";

struct commands_fixture : test_util::scene_env
{
	commands_fixture()
	{
		rig = put("rig.prefab.desc", PREFAB);
		put("lens.desc", LENS);
		for (const auto& [name, text] : { std::pair{ "w0", WORLD }, std::pair{ "w1", WORLD_1 } }) {
			auto world = load<scn::world_desc>(put(std::string(name) + ".desc", text));
			BOOST_REQUIRE(world);
			scene.world_descs.push_back(*world);
			scene.world_names.emplace_back(name);
			scene.world_tags.push_back(world->get_tag()); // as level_controller::populate_worlds_from_level does
		}
		scene.active_world_idx = 0;
		scene.reset_history();
		scene.mark_clean();
		scene.set_pusher([this] { ++pushes; return true; });
		scene.set_world_reloader([this](std::size_t world) { reloaded.push_back(world); return true; });

		services.base_descs = descs.get();
		services.base_resources = rs.get();
		services.base_assembler = assembler.get();
		registrations = edt::register_scene_commands(commands, { documents, selection, services, [this] { return gesture; },
			[this] { return index_pending ? std::optional<std::string>("the asset index is still being built, so a guid cannot be checked; call again when it is ready") : std::nullopt; } });
	}

	cmd::result call(const std::string& id, const std::string& args, cmd::origin from = cmd::origin::agent("s1"))
	{
		return commands.invoke(id, json::parse(args), from);
	}

	static std::string ref(std::vector<std::string> ids, const std::string& world = "w0")
	{
		std::string path;
		for (const auto& id : ids) path += (path.empty() ? "" : ",") + std::string("\"") + id + "\"";
		return R"({"context":")" + world + R"(","path":[)" + path + "]}";
	}

	prefab_node& root(std::size_t world = 0) { return scene.world_descs[world].get_root(); }

	static const prefab_node* child(const prefab_node& parent, std::uint64_t id)
	{
		for (const auto& node : parent.children) {
			if (node.node_id == id) return &node;
		}
		return nullptr;
	}

	static prefab_node& child_of(prefab_node& parent, std::uint64_t id)
	{
		return const_cast<prefab_node&>(*child(parent, id));
	}

	const edt::history_record& last_record() const
	{
		BOOST_REQUIRE(scene.history().next_undo());
		return *scene.history().next_undo();
	}

	res::tag rig;
	edt::editor_services services;
	edt::scene_document scene;
	edt::editor_events events;
	edt::document_manager documents{ scene, events };
	test_util::prefab_preview_kinds prefab_kinds{ documents, services };
	edt::selection_service selection{ events };
	cmd::command_registry commands;
	bool gesture = false;
	bool index_pending = false;
	int pushes = 0;
	std::vector<std::size_t> reloaded;
	std::vector<edt::registration> registrations;
};

const std::vector<const char*> all_commands = { "scene.node.create", "scene.node.delete", "scene.node.duplicate",
	"prefab.create_from_node", "scene.node.reparent", "scene.node.rename", "component.add", "component.remove", "component.set", "transform.set", "shape.add_base", "shape.update_nodes", "timeline.preview",
	"timeline.player.set_clip" };

}

namespace {

// A map of structures that hold a tag: a {guid, path} reference inside one of its values replaces what is there (#773).
struct icon_slot
{
	res::tag icon;
};
BOOST_DESCRIBE_STRUCT(icon_slot, (), (icon))

class slot_map_component : public desc::schema_desc<slot_map_component, desc::schema_kind::component>
{
public:
	static constexpr std::string_view __type = "probe.slot_map";

	std::map<std::string, icon_slot> slots;

	BOOST_DESCRIBE_CLASS(slot_map_component, (), (slots), (), ())
};

}

namespace desc
{
	template<>
	inline constexpr auto field_attrs<slot_map_component> = attrs(f("slots").ref("probe.icon_slot"));
}

namespace {

// Path <-> ID both ways, as the editor's asset database answers.
struct written_ids_index final : res::asset_index
{
	std::map<std::string, res::asset_id, std::less<>> ids;
	std::map<res::asset_id, res::tag> paths;

	void hold(const res::asset_id& id, std::string_view path)
	{
		ids.emplace(std::string(path), id);
		paths.insert_or_assign(id, res::tag{ std::string(path) });
	}
	std::optional<res::asset_id> id_of(const res::tag& tag) const override
	{
		const auto found = ids.find(tag.view());
		return found == ids.end() ? std::nullopt : std::optional{ found->second };
	}
	std::optional<res::tag> path_of(const res::asset_id& id) const override
	{
		const auto found = paths.find(id);
		return found == paths.end() ? std::nullopt : std::optional{ found->second };
	}
};

}

BOOST_FIXTURE_TEST_SUITE(edt_scene_commands_tests, commands_fixture)

BOOST_AUTO_TEST_CASE(the_commands_mutate_and_the_owners_table_allows_them_to_an_agent)
{
	for (const char* id : all_commands) {
		BOOST_TEST_CONTEXT(id) {
			const cmd::command_desc* command = commands.find(id);
			BOOST_REQUIRE(command != nullptr);
			BOOST_TEST(command->mutates);
			BOOST_TEST((command->risk == cmd::danger::none));
			BOOST_TEST((command->category == cmd::agent_category::scene_edit));
			BOOST_TEST((edt::default_mode(*command) == cmd::policy_mode::allow));
		}
	}
}

BOOST_AUTO_TEST_CASE(create_adds_a_node_the_agent_owns_in_the_history)
{
	const auto before = scene.generation();
	const auto created = call("scene.node.create", R"({"parent":)" + ref({}) + R"(,"name":"Probe",
		"components":{"camera_desc":{"type":"camera_desc","fields":{"fov":60.0}}}})");
	BOOST_REQUIRE_MESSAGE(created.ok, created.error);

	const auto& value = created.value.as_object();
	BOOST_TEST(value.at("generation").as_uint64() == scene.generation());
	BOOST_TEST(scene.generation() == before + 1);
	const auto& path = value.at("ref").as_object().at("path").as_array();
	BOOST_REQUIRE(path.size() == 1u);
	const auto id = desc::parse_node_id(std::string_view(path[0].as_string()));
	BOOST_REQUIRE(id.has_value());
	const prefab_node* probe = child(root(), *id);
	BOOST_REQUIRE(probe != nullptr);
	BOOST_TEST(probe->name == "Probe");
	BOOST_TEST(probe->components.at("camera_desc").overrides.at("fov").to_number<double>() == 60.0);

	BOOST_TEST(last_record().label == "Create node");
	BOOST_TEST((last_record().origin == cmd::origin::agent("s1")));
	BOOST_TEST(pushes == 1);
	BOOST_REQUIRE(scene.undo());
	BOOST_TEST(child(root(), *id) == nullptr);
}

BOOST_AUTO_TEST_CASE(a_refused_edit_changes_nothing)
{
	const auto before = scene.generation();
	const auto unknown = call("scene.node.create", R"({"parent":)" + ref({}) + R"(,
		"components":{"camera_desc":{"type":"camera_desc","fields":{"no_such_field":1}}}})");
	BOOST_TEST(!unknown.ok);
	BOOST_TEST(unknown.code == cmd::codes::invalid_args);
	BOOST_TEST(unknown.error.find("no_such_field") != std::string::npos);

	const auto bad_value = call("component.set", R"({"ref":)" + ref({ "00000000000000a2" }) + R"(,"key":"camera_desc","patch":{"fov":"wide"}})");
	BOOST_TEST(bad_value.code == cmd::codes::invalid_args);

	const auto no_type = call("component.add", R"({"ref":)" + ref({ "00000000000000a4" }) + R"(,"key":"x","type":"no_such_desc"})");
	BOOST_TEST(no_type.code == cmd::codes::invalid_args);

	const auto nowhere = call("scene.node.delete", R"({"ref":)" + ref({ "00000000000000ff" }) + "}");
	BOOST_TEST(nowhere.code == cmd::codes::not_found);

	BOOST_TEST(scene.generation() == before);
	BOOST_TEST(!scene.history().can_undo());
	BOOST_TEST(root().children.size() == 3u);
	BOOST_TEST(root().children[0].components.at("camera_desc").overrides.at("fov").to_number<double>() == 70.0);
}

BOOST_AUTO_TEST_CASE(delete_duplicate_rename_and_reparent)
{
	BOOST_REQUIRE(call("scene.node.rename", R"({"ref":)" + ref({ "00000000000000a4" }) + R"(,"name":"Box"})").ok);
	BOOST_TEST(child(root(), 0xa4)->name == "Box");

	const auto copy = call("scene.node.duplicate", R"({"ref":)" + ref({ "00000000000000a3" }) + "}");
	BOOST_REQUIRE_MESSAGE(copy.ok, copy.error);
	BOOST_REQUIRE(root().children.size() == 4u);
	const prefab_node& duplicate = root().children[2];
	BOOST_TEST(duplicate.name == "Crate_copy");
	BOOST_TEST(duplicate.node_id != 0xa3u);
	BOOST_REQUIRE(duplicate.children.size() == 1u);
	BOOST_TEST(duplicate.children[0].node_id != 0xb1u);

	const auto moved = call("scene.node.reparent", R"({"ref":)" + ref({ "00000000000000a4" }) + R"(,"parent":)" + ref({ "00000000000000a3" }) + R"(,"index":0})");
	BOOST_REQUIRE_MESSAGE(moved.ok, moved.error);
	BOOST_TEST(child(root(), 0xa4) == nullptr);
	BOOST_REQUIRE(child(root(), 0xa3)->children.size() == 2u);
	BOOST_TEST(child(root(), 0xa3)->children[0].node_id == 0xa4u);
	BOOST_TEST(json::serialize(moved.value.at("ref")) == R"({"context":"w0","path":["00000000000000a3","00000000000000a4"]})");

	const auto under_itself = call("scene.node.reparent", R"({"ref":)" + ref({ "00000000000000a3" }) + R"(,"parent":)" + ref({ "00000000000000a3", "00000000000000b1" }) + "}");
	BOOST_TEST(under_itself.code == cmd::codes::invalid_args);
	const auto root_delete = call("scene.node.delete", R"({"ref":)" + ref({}) + "}");
	BOOST_TEST(root_delete.code == cmd::codes::invalid_args);

	BOOST_REQUIRE(call("scene.node.delete", R"({"ref":)" + ref({ "00000000000000a2" }) + "}").ok);
	BOOST_TEST(child(root(), 0xa2) == nullptr);

	// Four edits, four records: undo walks them back.
	for (int i = 0; i < 4; ++i) BOOST_REQUIRE(scene.undo());
	BOOST_TEST(!scene.history().can_undo());
	BOOST_TEST(root().children.size() == 3u);
	BOOST_TEST(child(root(), 0xa4)->name == "Crate2");
}

// EPIC-82 14 (#1405): an instance link of the level follows the level's generation, so an agent's component.set under it is seen.
BOOST_AUTO_TEST_CASE(an_instance_link_of_the_level_sees_component_set_under_it)
{
	struct link_stub final : edt::document
	{
		std::string_view kind() const override { return "stub"; }
		const std::string& title() const override { return m_title; }
		const res::tag& source() const override { return m_source; }
		bool is_dirty() const override { return false; }
		std::uint64_t generation() const override { return 0; }
		std::string m_title = "Face";
		res::tag m_source = res::tag::null;
	};
	const std::string crate = ref({ "00000000000000a4" });
	BOOST_REQUIRE(call("component.add", R"({"ref":)" + crate + R"(,"key":"cam","type":"camera_desc","fields":{"fov":30.0}})").ok);
	const edt::document_id link = documents.open_instance(std::make_unique<link_stub>(), scene.id(), "world:w0/node:a4/cam/material");
	edt::link_follower follower(documents);
	std::vector<edt::document_id> told;
	follower.follow(link, [&told](edt::document_id id) { told.push_back(id); });
	BOOST_TEST(follower.tick() == 0u);

	BOOST_REQUIRE(call("component.set", R"({"ref":)" + crate + R"(,"key":"cam","patch":{"fov":45.0}})").ok);
	BOOST_TEST(follower.tick() == 1u);
	BOOST_TEST((told == std::vector<edt::document_id>{ link }), boost::test_tools::per_element());
	BOOST_TEST(follower.tick() == 0u);
}

BOOST_AUTO_TEST_CASE(component_edits_of_a_node_of_the_scene)
{
	const std::string crate = ref({ "00000000000000a4" });
	BOOST_REQUIRE(call("component.add", R"({"ref":)" + crate + R"(,"key":"cam","type":"camera_desc","fields":{"fov":30.0}})").ok);
	BOOST_TEST(child(root(), 0xa4)->components.at("cam").type_name == "camera_desc");
	const auto twice = call("component.add", R"({"ref":)" + crate + R"(,"key":"cam","type":"camera_desc"})");
	BOOST_TEST(twice.code == cmd::codes::invalid_args);

	BOOST_REQUIRE(call("component.set", R"({"ref":)" + crate + R"(,"key":"cam","patch":{"fov":45.0}})").ok);
	BOOST_TEST(child(root(), 0xa4)->components.at("cam").overrides.at("fov").to_number<double>() == 45.0);
	BOOST_REQUIRE(call("component.set", R"({"ref":)" + crate + R"(,"key":"cam","patch":{"fov":null}})").ok);
	BOOST_TEST(!child(root(), 0xa4)->components.at("cam").overrides.contains("fov"));

	BOOST_REQUIRE(call("component.remove", R"({"ref":)" + crate + R"(,"key":"cam"})").ok);
	BOOST_TEST(!child(root(), 0xa4)->components.contains("cam"));
	BOOST_TEST(call("component.remove", R"({"ref":)" + crate + R"(,"key":"cam"})").code == cmd::codes::not_found);

	BOOST_REQUIRE(call("transform.set", R"({"ref":)" + crate + R"(,"position":[1,2,3]})").ok);
	BOOST_TEST(child(root(), 0xa4)->position.y == 2.0f);
	BOOST_TEST(child(root(), 0xa4)->has_transform);
	BOOST_TEST(call("transform.set", R"({"ref":)" + crate + R"(,"position":[1,2]})").code == cmd::codes::invalid_args);
}

// A timeline player is added like any component with a schema; its preview is no field of it (#1539).
BOOST_AUTO_TEST_CASE(component_add_of_a_timeline_player_takes_its_fields_and_refuses_a_preview)
{
	const std::string crate = ref({ "00000000000000a4" });
	BOOST_REQUIRE(call("component.add", R"({"ref":)" + crate
		+ R"(,"key":"player","type":"timeline_player_desc","fields":{"clip":"res://flip.anim.desc","playing":false,"speed":2.0}})").ok);
	const auto& added = child(root(), 0xa4)->components.at("player");
	BOOST_TEST(added.type_name == "timeline_player_desc");
	BOOST_TEST(added.overrides.at("speed").to_number<double>() == 2.0);
	BOOST_TEST(!added.overrides.at("playing").as_bool());

	const auto preview = call("component.add", R"({"ref":)" + crate + R"(,"key":"other","type":"timeline_player_desc","fields":{"preview":true}})");
	BOOST_TEST(preview.code == cmd::codes::invalid_args);
	const auto speed = call("component.add", R"({"ref":)" + crate + R"(,"key":"other","type":"timeline_player_desc","fields":{"speed":"fast"}})");
	BOOST_TEST(speed.code == cmd::codes::invalid_args);
	BOOST_TEST(!child(root(), 0xa4)->components.contains("other"));
	const auto set_preview = call("component.set", R"({"ref":)" + crate + R"(,"key":"player","patch":{"preview":true}})");
	BOOST_TEST(set_preview.code == cmd::codes::invalid_args);
}

// material_desc's "uniforms" is one custom field since #1461: a patch below it merges into the object, and any name fits
// (the shader says what it means). The nested leaves of a schema are those of probe.nested (/uniforms/gloss, /uniforms/tint),
// laid out as the material's were before.
namespace {
	constexpr const char* add_material = R"(,"key":"mat","type":"material_desc"})";
	constexpr const char* nested_schema = R"({"name":"probe.nested","kind":"component","fields":[
		{"name":"gloss","key":"/uniforms/gloss","kind":"f32","default":32},
		{"name":"tint","key":"/uniforms/tint","kind":"vec4"}]})";
}

BOOST_AUTO_TEST_CASE(a_nested_patch_of_the_schema_leaves_is_applied_and_undone)
{
	const std::string crate = ref({ "00000000000000a4" });
	BOOST_REQUIRE(call("component.add", R"({"ref":)" + crate + add_material).ok);
	const auto set = call("component.set", R"({"ref":)" + crate
		+ R"(,"key":"mat","patch":{"uniforms":{"shininess":32,"albedo":[1,0,0,1]}}})");
	BOOST_REQUIRE_MESSAGE(set.ok, set.error);
	const auto& overrides = child(root(), 0xa4)->components.at("mat").overrides;
	const auto& uniforms = overrides.at("uniforms").as_object();
	BOOST_TEST(uniforms.at("shininess").to_number<double>() == 32.0);
	BOOST_REQUIRE(uniforms.at("albedo").as_array().size() == 4u);
	BOOST_TEST(uniforms.at("albedo").as_array()[0].to_number<double>() == 1.0);

	BOOST_REQUIRE(scene.undo()); // the nested patch was one step
	const auto& undone = child(root(), 0xa4)->components.at("mat").overrides;
	BOOST_TEST(!undone.contains("uniforms"));
	BOOST_REQUIRE(scene.undo()); // and the add before it another
	BOOST_TEST(!scene.history().can_undo());
}

// #1658: the text and the font of a text component are edited like any other field: one record each, and an undo takes each back.
BOOST_AUTO_TEST_CASE(the_text_and_the_font_of_a_text_component_are_set_and_undone_one_record_each)
{
	const std::string crate = ref({ "00000000000000a4" });
	BOOST_REQUIRE(call("component.add", R"({"ref":)" + crate + R"(,"key":"label","type":"text_desc"})").ok);
	const auto text = call("component.set", R"({"ref":)" + crate + R"(,"key":"label","patch":{"text":"first\nsecond"}})");
	BOOST_REQUIRE_MESSAGE(text.ok, text.error);
	const auto font = call("component.set", R"({"ref":)" + crate + R"(,"key":"label","patch":{"font":"res://fonts/Other.font.desc"}})");
	BOOST_REQUIRE_MESSAGE(font.ok, font.error);

	const auto& overrides = child(root(), 0xa4)->components.at("label").overrides;
	BOOST_TEST(std::string(overrides.at("text").as_string()) == "first\nsecond");
	BOOST_TEST(std::string(overrides.at("font").as_string()) == "res://fonts/Other.font.desc");

	BOOST_REQUIRE(scene.undo());
	const auto& after_font = child(root(), 0xa4)->components.at("label").overrides;
	BOOST_TEST(!after_font.contains("font"));
	BOOST_TEST(std::string(after_font.at("text").as_string()) == "first\nsecond");
	BOOST_REQUIRE(scene.undo());
	BOOST_TEST(!child(root(), 0xa4)->components.at("label").overrides.contains("text"));
	// The add before them is still there to undo.
	BOOST_TEST(scene.history().can_undo());
	BOOST_REQUIRE(scene.redo());
	BOOST_TEST(std::string(child(root(), 0xa4)->components.at("label").overrides.at("text").as_string()) == "first\nsecond");
	BOOST_REQUIRE(scene.redo());
	BOOST_TEST(std::string(child(root(), 0xa4)->components.at("label").overrides.at("font").as_string()) == "res://fonts/Other.font.desc");
	BOOST_TEST(!scene.history().can_redo());
}

// #1842: a path into an instance whose prefab is not there is not a wrong path.
BOOST_AUTO_TEST_CASE(a_path_into_an_instance_still_loading_is_busy_and_passes_once_loaded)
{
	const res::tag late = put("late.prefab.desc", PREFAB);
	child_of(root(1), 0xe1).components.at("inst").parent_desc = rs->require<desc::desc_base>(late);
	const std::string eye = ref({ "00000000000000e1", "00000000000000c1" }, "w1");
	const std::string args = R"({"ref":)" + eye + R"(,"key":"camera_desc","patch":{"fov":55}})";
	const auto before = scene.generation();

	const cmd::result waiting = call("component.set", args);
	BOOST_TEST(waiting.code == cmd::codes::busy, waiting.error);
	BOOST_TEST(scene.generation() == before);
	BOOST_TEST(!scene.history().can_undo());

	pump();
	const cmd::result loaded = call("component.set", args);
	BOOST_TEST(loaded.ok, loaded.error);
}

BOOST_AUTO_TEST_CASE(a_path_into_an_instance_whose_prefab_did_not_load_names_the_file)
{
	const res::tag broken = put("broken.prefab.desc", "{broken");
	child_of(root(1), 0xe1).components.at("inst").parent_desc = rs->require<desc::desc_base>(broken);
	pump();
	const auto before = scene.generation();

	const cmd::result refused = call("component.set", R"({"ref":)" + ref({ "00000000000000e1", "00000000000000c1" }, "w1")
		+ R"(,"key":"camera_desc","patch":{"fov":55}})");
	BOOST_TEST(refused.code == cmd::codes::failed, refused.error);
	BOOST_TEST(refused.error.find("broken.prefab.desc") != std::string::npos, refused.error);
	BOOST_TEST(scene.generation() == before);
	BOOST_TEST(!scene.history().can_undo());
}

BOOST_AUTO_TEST_CASE(a_path_through_a_nested_instance_without_its_file_names_it_and_a_wrong_path_is_not_found)
{
	const res::tag outer = put("outer.prefab.desc", R"({"__type":"prefab_desc","__version":5,"children":[
		{"__id":"00000000000000f1","name":"nest","components":{"inst":{"__type":"prefab_desc","__parent":"memory://t/gone.prefab.desc"}}}]})");
	child_of(root(1), 0xe1).components.at("inst").parent_desc = rs->require<desc::desc_base>(outer);
	pump();
	const auto set = [this](std::vector<std::string> ids) {
		return call("component.set", R"({"ref":)" + ref(std::move(ids), "w1") + R"(,"key":"camera_desc","patch":{"fov":55}})");
	};

	const cmd::result nested = set({ "00000000000000e1", "00000000000000f1", "00000000000000c1" });
	BOOST_TEST(nested.code == cmd::codes::failed, nested.error);
	BOOST_TEST(nested.error.find("gone.prefab.desc") != std::string::npos, nested.error);
	BOOST_TEST(set({ "00000000000000e1", "00000000000000ff" }).code == cmd::codes::not_found);
	BOOST_TEST(set({ "00000000000000e2", "00000000000000c1" }).code == cmd::codes::not_found);
	BOOST_TEST(!scene.history().can_undo());
}

BOOST_AUTO_TEST_CASE(a_path_through_a_nested_instance_still_loading_is_busy_and_passes_once_loaded)
{
	const res::tag outer = put("outer.prefab.desc", R"({"__type":"prefab_desc","__version":5,"children":[
		{"__id":"00000000000000f1","name":"nest","components":{"inst":{"__type":"prefab_desc","__parent":"memory://t/rig.prefab.desc"}}}]})");
	auto loaded = load<scn::prefab_desc>(outer);
	BOOST_REQUIRE(loaded);
	const res::tag late = put("late.prefab.desc", PREFAB);
	child_of(loaded->get_root(), 0xf1).components.at("inst").parent_desc = rs->require<desc::desc_base>(late);
	child_of(root(1), 0xe1).components.at("inst").parent_desc = rs->require<desc::desc_base>(outer);
	const std::string args = R"({"ref":)" + ref({ "00000000000000e1", "00000000000000f1", "00000000000000c1" }, "w1")
		+ R"(,"key":"camera_desc","patch":{"fov":55}})";

	const cmd::result waiting = call("component.set", args);
	BOOST_TEST(waiting.code == cmd::codes::busy, waiting.error);
	BOOST_TEST(!scene.history().can_undo());

	pump();
	const cmd::result passed = call("component.set", args);
	BOOST_TEST(passed.ok, passed.error);
}

BOOST_AUTO_TEST_CASE(a_nested_patch_inside_a_prefab_instance_becomes_override_records)
{
	const std::string eye = ref({ "00000000000000e1", "00000000000000c1" }, "w1");
	const auto set = call("component.set", R"({"ref":)" + eye
		+ R"(,"key":"material","patch":{"uniforms":{"shininess":64}}})");
	BOOST_REQUIRE_MESSAGE(set.ok, set.error);
	const prefab_node& inst = *child(root(1), 0xe1);
	// the editor writes a diff of the component as the value of one record at ""
	BOOST_TEST(std::ranges::any_of(inst.overrides, [](const scn::override_record& r) {
		return r.component == "material" && r.path.empty() && r.value.is_object()
			&& r.value.as_object().contains("uniforms") && r.value.as_object().at("uniforms").as_object().contains("shininess"); }));

	BOOST_TEST(call("component.set", R"({"ref":)" + eye
		+ R"(,"key":"material","patch":{"defines":3}})").code == cmd::codes::invalid_args);

	BOOST_REQUIRE(scene.undo());
	BOOST_TEST(!scene.history().can_undo());
}

BOOST_AUTO_TEST_CASE(a_patch_that_changes_nothing_commits_nothing_and_leaves_no_empty_object)
{
	const std::string crate = ref({ "00000000000000a4" });
	BOOST_REQUIRE(call("component.add", R"({"ref":)" + crate + add_material).ok);
	const auto before = scene.generation();
	const auto steps = scene.history().size();
	for (const char* patch : { R"({"uniforms":{}})", R"({"uniforms":{"shininess":null}})", R"({"uniforms":{"shininess":null,"albedo":null}})" }) {
		BOOST_TEST_INFO(patch);
		const auto result = call("component.set", R"({"ref":)" + crate + R"(,"key":"mat","patch":)" + patch + "}");
		BOOST_REQUIRE_MESSAGE(result.ok, result.error);
	}
	BOOST_TEST(scene.generation() == before);
	BOOST_TEST(scene.history().size() == steps);
	BOOST_TEST(!child(root(), 0xa4)->components.at("mat").overrides.contains("uniforms"));

	// A nested object the patch empties by nulls goes.
	BOOST_REQUIRE(call("component.set", R"({"ref":)" + crate + R"(,"key":"mat","patch":{"uniforms":{"shininess":5}}})").ok);
	BOOST_REQUIRE(call("component.set", R"({"ref":)" + crate + R"(,"key":"mat","patch":{"uniforms":{"shininess":null}}})").ok);
	BOOST_TEST(!child(root(), 0xa4)->components.at("mat").overrides.contains("uniforms"));
}

BOOST_AUTO_TEST_CASE(a_nested_field_is_refused_with_its_whole_path)
{
	BOOST_REQUIRE(descs->register_schema(desc::parse_type_schema(json::parse(nested_schema).as_object(), &descs->schemas())));
	const std::string crate = ref({ "00000000000000a4" });
	BOOST_REQUIRE(call("component.add", R"({"ref":)" + crate + R"(,"key":"nested","type":"probe.nested"})").ok);
	const auto before = scene.generation();
	const auto steps = scene.history().size();
	const auto unknown = call("component.set", R"({"ref":)" + crate
		+ R"(,"key":"nested","patch":{"uniforms":{"gloss":10,"glow":[1,1,1,1]}}})");
	BOOST_TEST(unknown.code == cmd::codes::invalid_args);
	BOOST_TEST(unknown.error.find("uniforms/glow (no such field)") != std::string::npos);

	const auto not_fitting = call("component.set", R"({"ref":)" + crate
		+ R"(,"key":"nested","patch":{"uniforms":{"gloss":"hard"}}})");
	BOOST_TEST(not_fitting.code == cmd::codes::invalid_args);
	BOOST_TEST(not_fitting.error.find("uniforms/gloss (the value does not fit)") != std::string::npos);

	const auto no_container = call("component.set", R"({"ref":)" + crate + R"(,"key":"nested","patch":{"uniforms":{"gloss":{"x":1}}}})");
	BOOST_TEST(no_container.code == cmd::codes::invalid_args);

	BOOST_TEST(scene.generation() == before);
	BOOST_TEST(scene.history().size() == steps);
}

// #1461: a material takes a value of any name below "uniforms"; a field the schema lacks is still refused.
BOOST_AUTO_TEST_CASE(a_material_takes_uniforms_of_any_name)
{
	const std::string crate = ref({ "00000000000000a4" });
	BOOST_REQUIRE(call("component.add", R"({"ref":)" + crate + add_material).ok);
	const auto glow = call("component.set", R"({"ref":)" + crate + R"(,"key":"mat","patch":{"uniforms":{"glow":[1,1,1,1]}}})");
	BOOST_REQUIRE_MESSAGE(glow.ok, glow.error);
	BOOST_TEST(child(root(), 0xa4)->components.at("mat").overrides.at("uniforms").as_object().contains("glow"));
	const auto unknown = call("component.set", R"({"ref":)" + crate + R"(,"key":"mat","patch":{"glow":1}})");
	BOOST_TEST(unknown.code == cmd::codes::invalid_args);
}

BOOST_AUTO_TEST_CASE(a_new_component_may_carry_nested_fields)
{
	const std::string crate = ref({ "00000000000000a4" });
	const auto added = call("component.add", R"({"ref":)" + crate
		+ R"(,"key":"mat","type":"material_desc","fields":{"uniforms":{"shininess":10,"albedo":[0,1,0,1]}}})");
	BOOST_REQUIRE_MESSAGE(added.ok, added.error);
	BOOST_TEST(child(root(), 0xa4)->components.at("mat").overrides.at("uniforms").as_object().at("albedo").as_array().size() == 4u);
	BOOST_TEST(call("component.add", R"({"ref":)" + crate
		+ R"(,"key":"mat2","type":"material_desc","fields":{"nope":1}})").code == cmd::codes::invalid_args);
}

BOOST_AUTO_TEST_CASE(a_new_component_keeps_no_nulls)
{
	const std::string crate = ref({ "00000000000000a4" });
	const auto added = call("component.add", R"({"ref":)" + crate
		+ R"(,"key":"mat","type":"material_desc","fields":{"queue":"transparent","render_mode":null,"uniforms":{"shininess":null}}})");
	BOOST_REQUIRE_MESSAGE(added.ok, added.error);
	const auto& overrides = child(root(), 0xa4)->components.at("mat").overrides;
	BOOST_TEST(overrides.at("queue").as_string() == "transparent");
	BOOST_TEST(!overrides.contains("render_mode"));
	BOOST_TEST(!overrides.contains("uniforms"));
}

BOOST_AUTO_TEST_CASE(inside_a_prefab_instance_only_overrides)
{
	const std::string eye = ref({ "00000000000000e1", "00000000000000c1" }, "w1");
	BOOST_TEST(call("scene.node.create", R"({"parent":)" + eye + "}").code == cmd::codes::failed);
	BOOST_TEST(call("scene.node.delete", R"({"ref":)" + eye + "}").code == cmd::codes::failed);
	BOOST_TEST(call("component.add", R"({"ref":)" + eye + R"(,"key":"x","type":"camera_desc"})").code == cmd::codes::failed);
	// A path below a plain node leads nowhere.
	BOOST_TEST(call("scene.node.rename", R"({"ref":)" + ref({ "00000000000000e2", "00000000000000c1" }, "w1") + R"(,"name":"x"})").code == cmd::codes::not_found);

	const auto set = call("component.set", R"({"ref":)" + eye + R"(,"key":"camera_desc","patch":{"fov":55.0}})");
	BOOST_REQUIRE_MESSAGE(set.ok, set.error);
	const prefab_node& inst = *child(root(1), 0xe1);
	BOOST_REQUIRE(inst.overrides.size() == 1u);
	BOOST_TEST((inst.overrides[0].target == std::vector<std::uint64_t>{ 0xc1 }));
	BOOST_TEST(inst.overrides[0].component == "camera_desc");

	const auto moved = call("transform.set", R"({"ref":)" + eye + R"(,"position":[0,5,0]})");
	BOOST_REQUIRE_MESSAGE(moved.ok, moved.error);
	BOOST_TEST(inst.overrides.size() > 1u);
	BOOST_TEST(scene.history().size() == 2u);
}

BOOST_AUTO_TEST_CASE(an_edit_built_on_an_old_generation_is_stale)
{
	const auto now = scene.generation();
	const auto stale = call("scene.node.rename", R"({"ref":)" + ref({ "00000000000000a4" }) + R"(,"name":"Box","expected_generation":)" + std::to_string(now + 7) + "}");
	BOOST_TEST(stale.code == cmd::codes::stale);
	BOOST_TEST(stale.value.at("generation").as_uint64() == now);
	BOOST_TEST(child(root(), 0xa4)->name == "Crate2");

	BOOST_REQUIRE(call("scene.node.rename", R"({"ref":)" + ref({ "00000000000000a4" }) + R"(,"name":"Box","expected_generation":)" + std::to_string(now) + "}").ok);

	cmd::call request;
	request.args = json::parse(R"({"ref":)" + ref({ "00000000000000a4" }) + R"(,"name":"Bin"})");
	request.from = cmd::origin::agent("s1");
	request.expected_generation = now;
	BOOST_TEST(commands.invoke("scene.node.rename", request).code == cmd::codes::stale);
}

BOOST_AUTO_TEST_CASE(an_agent_waits_for_the_persons_gesture)
{
	gesture = true;
	const std::string args = R"({"ref":)" + ref({ "00000000000000a4" }) + R"(,"name":"Box"})";
	BOOST_TEST(call("scene.node.rename", args).code == cmd::codes::busy);
	BOOST_TEST(child(root(), 0xa4)->name == "Crate2");
	// The person's own scripts are not held back by their gesture.
	BOOST_TEST(call("scene.node.rename", args, cmd::origin::ui()).ok);
	BOOST_TEST((last_record().origin == cmd::origin::ui()));
}

BOOST_AUTO_TEST_CASE(an_edit_of_another_world_reloads_that_world_only)
{
	BOOST_REQUIRE(call("scene.node.rename", R"({"ref":)" + ref({ "00000000000000e2" }, "w1") + R"(,"name":"Renamed"})").ok);
	BOOST_TEST((reloaded == std::vector<std::size_t>{ 1 }), boost::test_tools::per_element());
	BOOST_TEST(pushes == 0);

	BOOST_REQUIRE(scene.undo());
	BOOST_TEST(child(root(1), 0xe2)->name == "Other");
	BOOST_REQUIRE(scene.redo());
	BOOST_TEST(child(root(1), 0xe2)->name == "Renamed");
	BOOST_TEST((reloaded == std::vector<std::size_t>{ 1, 1, 1 }), boost::test_tools::per_element());
	BOOST_TEST(pushes == 0);
}

BOOST_AUTO_TEST_CASE(an_edit_that_changes_nothing_commits_nothing)
{
	const auto before = scene.generation();
	const auto renamed = call("scene.node.rename", R"({"ref":)" + ref({ "00000000000000a4" }) + R"(,"name":"Crate2"})");
	BOOST_REQUIRE(renamed.ok);
	BOOST_TEST(renamed.value.as_object().at("unchanged").as_bool());
	BOOST_TEST(scene.generation() == before);
	BOOST_TEST(pushes == 0);
	BOOST_TEST(!scene.history().can_undo());
}

BOOST_AUTO_TEST_CASE(an_edit_clears_the_selection)
{
	edt::selection picked;
	picked.world = "w0";
	picked.path = { 0xa4 };
	selection.select(picked);
	BOOST_REQUIRE(selection.has_selection());

	BOOST_REQUIRE(call("scene.node.delete", R"({"ref":)" + ref({ "00000000000000a4" }) + "}").ok);
	BOOST_TEST(!selection.has_selection());
}

BOOST_AUTO_TEST_CASE(a_component_that_only_references_a_desc_has_that_desc_type)
{
	// "key": "<tag>" is the component with no type of its own (in the object form the key is the type).
	BOOST_REQUIRE(child(root(1), 0xe3)->components.at("lens").type_name.empty());
	const std::string lens = ref({ "00000000000000e3" }, "w1");
	const auto set = call("component.set", R"({"ref":)" + lens + R"(,"key":"lens","patch":{"fov":33.0}})");
	BOOST_REQUIRE_MESSAGE(set.ok, set.error);
	BOOST_TEST(child(root(1), 0xe3)->components.at("lens").overrides.at("fov").to_number<double>() == 33.0);

	const auto unknown = call("component.set", R"({"ref":)" + lens + R"(,"key":"lens","patch":{"no_such_field":1}})");
	BOOST_TEST(unknown.code == cmd::codes::invalid_args);
	BOOST_TEST(unknown.error.find("camera_desc") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(an_edit_to_how_things_are_says_unchanged_and_keeps_the_generation)
{
	const std::string crate = ref({ "00000000000000a4" });
	BOOST_REQUIRE(call("transform.set", R"({"ref":)" + crate + R"(,"position":[1,2,3]})").ok);
	const auto generation = scene.generation();
	const auto records = scene.history().size();

	for (const std::string& args : {
			R"({"ref":)" + crate + R"(,"position":[1,2,3]})",
			R"({"ref":)" + crate + R"(,"name":"Crate2"})",
			R"({"ref":)" + crate + R"(,"parent":)" + ref({}) + R"(,"index":2})",
			R"({"ref":)" + crate + R"(,"parent":)" + ref({}) + "}",
			R"({"ref":)" + crate + R"(,"parent":)" + ref({}) + R"(,"index":99})" }) {
		const std::string id = args.find("position") != std::string::npos ? "transform.set"
			: args.find("name") != std::string::npos ? "scene.node.rename" : "scene.node.reparent";
		BOOST_TEST_CONTEXT(id << " " << args) {
			const auto outcome = call(id, args);
			BOOST_REQUIRE_MESSAGE(outcome.ok, outcome.error);
			BOOST_TEST(outcome.value.as_object().at("unchanged").as_bool());
			BOOST_TEST(scene.generation() == generation);
		}
	}
	BOOST_TEST(scene.history().size() == records);
}

BOOST_AUTO_TEST_CASE(a_commit_that_changed_no_desc_still_rebuilds_the_active_world)
{
	// A gizmo drag that an override rounds back to the base: the desc is as it was, the live entity is not.
	scene.commit("Move entity");
	BOOST_TEST(pushes == 1);
	BOOST_TEST(!scene.history().can_undo());
}

BOOST_AUTO_TEST_CASE(arguments_that_do_not_fit_are_refused)
{
	const std::string crate = ref({ "00000000000000a4" });
	BOOST_TEST(call("transform.set", R"({"ref":)" + crate + R"(,"scale":[1,1e39,1]})").code == cmd::codes::invalid_args);
	BOOST_TEST(call("scene.node.rename", R"({"ref":)" + crate + R"(,"name":"a\u0001b"})").code == cmd::codes::invalid_args);
	BOOST_TEST(call("scene.node.rename", R"({"ref":)" + crate + R"(,"name":")" + std::string(257, 'x') + R"("})").code == cmd::codes::invalid_args);
	BOOST_TEST(call("scene.node.rename", R"({"ref":)" + crate + R"(,"name":")" + std::string(256, 'x') + R"("})").ok);
	BOOST_TEST(call("component.add", R"({"ref":)" + crate + R"(,"key":"__type","type":"camera_desc"})").code == cmd::codes::invalid_args);
	BOOST_TEST(call("scene.node.create", R"({"parent":)" + ref({}) + R"(,"components":{"__parent":{"type":"camera_desc"}}})").code == cmd::codes::invalid_args);
	BOOST_TEST(call("scene.node.create", R"({"parent":)" + ref({}) + R"(,"components":{"":{"type":"camera_desc"}}})").code == cmd::codes::invalid_args);

	// 0: not given, so the generation of the call still counts.
	cmd::call request;
	request.args = json::parse(R"({"ref":)" + crate + R"(,"name":"Bin","expected_generation":0})");
	request.from = cmd::origin::agent("s1");
	request.expected_generation = scene.generation() + 3;
	BOOST_TEST(commands.invoke("scene.node.rename", request).code == cmd::codes::stale);
}

BOOST_AUTO_TEST_CASE(a_create_with_one_bad_component_creates_nothing)
{
	const auto created = call("scene.node.create", R"({"parent":)" + ref({}) + R"(,"components":{
		"good":{"type":"camera_desc","fields":{"fov":50.0}},
		"bad":{"type":"camera_desc","fields":{"no_such_field":1}}}})");
	BOOST_TEST(created.code == cmd::codes::invalid_args);
	BOOST_TEST(root().children.size() == 3u);
	BOOST_TEST(!scene.history().can_undo());
}

BOOST_AUTO_TEST_CASE(shape_add_base_creates_a_node_with_the_mesh_of_a_ready_made_shape_and_its_scale)
{
	const auto created = call("shape.add_base", R"({"parent":)" + ref({}) + R"(,"shape":"box","scale":[2.0,3.0,4.0]})");
	BOOST_REQUIRE_MESSAGE(created.ok, created.error);
	const auto& path = created.value.at("ref").as_object().at("path").as_array();
	BOOST_REQUIRE(path.size() == 1u);
	const prefab_node* node = child(root(), *desc::parse_node_id(std::string_view(path[0].as_string())));
	BOOST_REQUIRE(node != nullptr);
	BOOST_TEST(node->name == "box");
	BOOST_TEST(node->has_transform);
	BOOST_TEST(node->scale == glm::vec3(2.f, 3.f, 4.f));
	const json::object& mesh = node->components.at("mesh").overrides;
	BOOST_TEST(node->components.at("mesh").type_name == "mesh_node_desc");
	BOOST_TEST(std::string(mesh.at("geometry").as_string()) == "res://shapes/box.geom.desc");
	BOOST_TEST(mesh.at("vx_begin").to_number<int>() == 0);
	BOOST_TEST(mesh.at("vx_end").to_number<int>() == 24);
	BOOST_TEST(mesh.at("ind_end").to_number<int>() == 36);
	BOOST_TEST(std::string(mesh.at("material").as_string()) == "res://materials/default_lit.mat.desc");
	BOOST_TEST(last_record().label == "Add shape");
	BOOST_REQUIRE(scene.undo());
	BOOST_TEST(root().children.size() == 3u);
}

BOOST_AUTO_TEST_CASE(shape_add_base_keeps_the_material_it_is_given)
{
	const auto created = call("shape.add_base", R"({"parent":)" + ref({}) + R"(,"shape":"box","material":"res://base_material.desc"})");
	BOOST_REQUIRE_MESSAGE(created.ok, created.error);
	const auto& path = created.value.at("ref").as_object().at("path").as_array();
	const prefab_node* node = child(root(), *desc::parse_node_id(std::string_view(path[0].as_string())));
	BOOST_REQUIRE(node != nullptr);
	BOOST_TEST(std::string(node->components.at("mesh").overrides.at("material").as_string()) == "res://base_material.desc");
}

BOOST_AUTO_TEST_CASE(shape_add_base_refuses_an_unknown_shape_a_bad_scale_and_a_bad_parent_and_changes_nothing)
{
	const auto before = scene.generation();
	const auto unknown = call("shape.add_base", R"({"parent":)" + ref({}) + R"(,"shape":"torus"})");
	BOOST_TEST(unknown.code == cmd::codes::invalid_args);
	BOOST_TEST(unknown.error.find("capsule_m") != std::string::npos);
	BOOST_TEST(call("shape.add_base", R"({"parent":)" + ref({}) + R"(,"shape":"box","scale":[1.0,2.0]})").code == cmd::codes::invalid_args);
	BOOST_TEST(call("shape.add_base", R"({"parent":)" + ref({ "00000000000000ff" }) + R"(,"shape":"box"})").code == cmd::codes::not_found);
	BOOST_TEST(scene.generation() == before);
	BOOST_TEST(root().children.size() == 3u);
}

BOOST_AUTO_TEST_CASE(shape_add_base_refuses_a_scale_that_turns_the_mesh_inside_out)
{
	for (const char* scale : { "[1.0,-1.0,1.0]", "[0.0,1.0,1.0]" }) {
		BOOST_TEST_CONTEXT(scale) {
			BOOST_TEST(call("shape.add_base", R"({"parent":)" + ref({}) + R"(,"shape":"box","scale":)" + scale + "}").code == cmd::codes::invalid_args);
		}
	}
	BOOST_TEST(root().children.size() == 3u);
}

BOOST_AUTO_TEST_CASE(create_takes_a_transform_for_the_node)
{
	const auto created = call("scene.node.create", R"({"parent":)" + ref({}) + R"(,"name":"Placed","position":[1.0,2.0,3.0],"scale":[2.0,2.0,2.0]})");
	BOOST_REQUIRE_MESSAGE(created.ok, created.error);
	const auto& path = created.value.at("ref").as_object().at("path").as_array();
	const prefab_node* node = child(root(), *desc::parse_node_id(std::string_view(path[0].as_string())));
	BOOST_REQUIRE(node != nullptr);
	BOOST_TEST(node->has_transform);
	BOOST_TEST(node->position == glm::vec3(1.f, 2.f, 3.f));
	BOOST_TEST(node->scale == glm::vec3(2.f));
	BOOST_TEST(call("scene.node.create", R"({"parent":)" + ref({}) + R"(,"position":[1.0]})").code == cmd::codes::invalid_args);
}

BOOST_AUTO_TEST_CASE(shape_update_nodes_is_not_a_tool_an_agent_can_call_and_shape_add_base_is)
{
	BOOST_REQUIRE(commands.find("shape.update_nodes") != nullptr);
	BOOST_TEST(!commands.find("shape.update_nodes")->expose_as_tool);
	BOOST_TEST(commands.find("shape.add_base")->expose_as_tool);
}

BOOST_AUTO_TEST_CASE(shape_update_nodes_gives_the_nodes_that_draw_a_geometry_its_new_range_in_one_edit)
{
	const auto mesh = [&](const char* geometry, int vx_end, int ind_end) {
		return call("scene.node.create", R"({"parent":)" + ref({}) + R"(,"components":{"mesh":{"type":"mesh_node_desc","fields":{"geometry":")" + geometry
			+ R"(","vx_begin":0,"vx_end":)" + std::to_string(vx_end) + R"(,"ind_begin":0,"ind_end":)" + std::to_string(ind_end) + "}}}}");
	};
	BOOST_REQUIRE(mesh("res://shapes/x.geom.desc", 24, 36).ok);
	BOOST_REQUIRE(mesh("res://shapes/x.geom.desc", 24, 36).ok);
	BOOST_REQUIRE(mesh("res://shapes/other.geom.desc", 24, 36).ok);
	const auto records_before = scene.history().can_undo();
	BOOST_TEST(records_before);
	const auto generation = scene.generation();

	const std::string range = R"({"geometry":"res://shapes/x.geom.desc","vx_begin":0,"vx_end":100,"ind_begin":0,"ind_end":200})";
	const auto updated = call("shape.update_nodes", range);
	BOOST_REQUIRE_MESSAGE(updated.ok, updated.error);
	BOOST_TEST(updated.value.at("updated").to_number<int>() == 2);
	BOOST_TEST(scene.generation() == generation + 1);
	// The files cannot be taken back, so no undo may give the nodes their old range over the new mesh.
	BOOST_TEST(!scene.history().can_undo());

	int moved = 0;
	int untouched = 0;
	for (const auto& node : root().children) {
		const auto found = node.components.find("mesh");
		if (found == node.components.end()) continue;
		const bool is_x = std::string(found->second.overrides.at("geometry").as_string()) == "res://shapes/x.geom.desc";
		const int vx_end = found->second.overrides.at("vx_end").to_number<int>();
		(is_x ? moved : untouched) += (is_x ? vx_end == 100 : vx_end == 24) ? 1 : 0;
	}
	BOOST_TEST(moved == 2);
	BOOST_TEST(untouched == 1);

	const auto again = call("shape.update_nodes", range);
	BOOST_REQUIRE_MESSAGE(again.ok, again.error);
	BOOST_TEST(again.value.at("updated").to_number<int>() == 0);
	BOOST_TEST(scene.generation() == generation + 1);

	BOOST_TEST(!scene.undo());
	BOOST_TEST(root().children[3].components.at("mesh").overrides.at("vx_end").to_number<int>() == 100);
	BOOST_TEST(call("shape.update_nodes", R"({"geometry":"res://shapes/x.geom.desc","vx_begin":0,"vx_end":-1,"ind_begin":0,"ind_end":1})").code == cmd::codes::invalid_args);
}

BOOST_AUTO_TEST_CASE(shape_update_nodes_that_changes_no_node_keeps_the_history)
{
	BOOST_REQUIRE(call("scene.node.create", R"({"parent":)" + ref({}) + R"(,"components":{"mesh":{"type":"mesh_node_desc","fields":{"geometry":"res://shapes/x.geom.desc","vx_begin":0,"vx_end":24,"ind_begin":0,"ind_end":36}}}})").ok);
	BOOST_REQUIRE(scene.history().can_undo());

	const auto same = call("shape.update_nodes", R"({"geometry":"res://shapes/x.geom.desc","vx_begin":0,"vx_end":24,"ind_begin":0,"ind_end":36})");

	BOOST_REQUIRE_MESSAGE(same.ok, same.error);
	BOOST_TEST(same.value.at("updated").to_number<int>() == 0);
	BOOST_TEST(scene.history().can_undo());
}

BOOST_AUTO_TEST_CASE(copies_get_free_names_and_moves_stay_in_their_world)
{
	const std::string crate = ref({ "00000000000000a3" });
	BOOST_REQUIRE(call("scene.node.duplicate", R"({"ref":)" + crate + "}").ok);
	BOOST_REQUIRE(call("scene.node.duplicate", R"({"ref":)" + crate + "}").ok);
	std::vector<std::string> names;
	for (const auto& node : root().children) names.push_back(node.name);
	BOOST_TEST((names == std::vector<std::string>{ "MainCamera", "Crate", "Crate_copy_1", "Crate_copy", "Crate2" }), boost::test_tools::per_element());

	BOOST_TEST(call("scene.node.reparent", R"({"ref":)" + crate + R"(,"parent":)" + ref({}, "w1") + "}").code == cmd::codes::invalid_args);
	BOOST_TEST(call("scene.node.reparent", R"({"ref":)" + ref({}) + R"(,"parent":)" + crate + "}").code == cmd::codes::invalid_args);
}

BOOST_AUTO_TEST_CASE(a_copy_of_an_instance_keeps_its_overrides_on_the_prefab)
{
	const std::string eye = ref({ "00000000000000e1", "00000000000000c1" }, "w1");
	BOOST_REQUIRE(call("component.set", R"({"ref":)" + eye + R"(,"key":"camera_desc","patch":{"fov":55.0}})").ok);

	const auto copy = call("scene.node.duplicate", R"({"ref":)" + ref({ "00000000000000e1" }, "w1") + "}");
	BOOST_REQUIRE_MESSAGE(copy.ok, copy.error);
	const prefab_node& original = *child(root(1), 0xe1);
	const prefab_node& duplicate = root(1).children[1];
	BOOST_TEST(duplicate.node_id != original.node_id);
	BOOST_TEST(duplicate.name == "Inst_copy");
	// The records address the prefab's content, which keeps its ids.
	BOOST_REQUIRE(duplicate.overrides.size() == original.overrides.size());
	BOOST_TEST((duplicate.overrides[0].target == std::vector<std::uint64_t>{ 0xc1 }));
}

BOOST_AUTO_TEST_CASE(values_written_inside_an_instance_and_back)
{
	const std::string eye = ref({ "00000000000000e1", "00000000000000c1" }, "w1");
	BOOST_REQUIRE(call("component.set", R"({"ref":)" + eye + R"(,"key":"camera_desc","patch":{"fov":55.0}})").ok);
	BOOST_REQUIRE(call("transform.set", R"({"ref":)" + eye + R"(,"position":[0,5,0]})").ok);

	const prefab_node& inst = *child(root(1), 0xe1);
	const auto base = edt::override_edit::find_base_node(*assembler, inst, std::vector<std::uint64_t>{ 0xc1 }, res::tag{});
	BOOST_REQUIRE(base.has_value());
	const auto effective = edt::override_edit::effective_component(inst, std::vector<std::uint64_t>{ 0xc1 }, "camera_desc",
		edt::override_edit::component_json(base->components.at("camera_desc")));
	BOOST_TEST(effective.at("fov").to_number<double>() == 55.0);
	glm::vec3 position{}, rotation{}, scale{ 1.0f };
	edt::override_edit::effective_transform(inst, std::vector<std::uint64_t>{ 0xc1 }, *base, position, rotation, scale);
	BOOST_TEST(position.y == 5.0f);
	BOOST_TEST(std::ranges::any_of(inst.overrides, [](const scn::override_record& r) { return r.component == scn::transform_pseudo_component; }));

	BOOST_REQUIRE(call("component.set", R"({"ref":)" + eye + R"(,"key":"camera_desc","patch":{"fov":null}})").ok);
	BOOST_TEST(std::ranges::none_of(inst.overrides, [](const scn::override_record& r) { return r.component == "camera_desc"; }));

	// The prefab itself is not touched.
	auto prefab = load<scn::prefab_desc>(rig);
	BOOST_REQUIRE(prefab);
	BOOST_TEST(prefab->get_root().children[0].components.at("camera_desc").overrides.at("fov").to_number<double>() == 40.0);
}

// #2021: what the Inspector shows after an edit on the root of a nested instance is what the scene builds, and an undo gives the
// level its bytes back.
BOOST_AUTO_TEST_CASE(an_edit_on_the_root_of_a_nested_instance_is_what_the_scene_builds_and_is_undone)
{
	put("robot.prefab.desc", R"({"__type":"prefab_desc","__version":5,"transform":{"scale":[2,2,2]},
		"components":{"camera_desc":{"__type":"camera_desc","__version":2,"fov":40.0,"near_distance":0.5}}})");
	put("squad.prefab.desc", R"({"__type":"prefab_desc","__version":5,"children":[{"__id":"00000000000000f1","name":"first",
		"components":{"body":{"__type":"prefab_desc","__parent":"memory://t/robot.prefab.desc"}}}]})");
	auto world = load<scn::world_desc>(put("w2.desc", R"({"__type":"world_desc","__version":6,"name":"w2","systems":[],"children":[
		{"__id":"00000000000000d1","name":"Squad","components":{"inst":{"__type":"prefab_desc","__parent":"memory://t/squad.prefab.desc"}}}]})"));
	BOOST_REQUIRE(world);
	pump();
	scene.world_descs.push_back(*world);
	scene.world_names.emplace_back("w2");
	scene.world_tags.push_back(world->get_tag());
	scene.active_world_idx = 2;
	scene.reset_history();
	const auto written = [this] { return json::serialize(json::value(scn::level_desc::build_json("lv", scene.world_descs, *descs, {}))); };
	const std::string before = written();

	const std::string first = ref({ "00000000000000d1", "00000000000000f1" }, "w2");
	const auto set = call("component.set", R"({"ref":)" + first + R"(,"key":"camera_desc","patch":{"fov":55.0}})");
	BOOST_REQUIRE_MESSAGE(set.ok, set.error);
	const auto moved = call("transform.set", R"({"ref":)" + first + R"(,"position":[0,5,0]})");
	BOOST_REQUIRE_MESSAGE(moved.ok, moved.error);

	const prefab_node& owner = *child(root(2), 0xd1);
	const std::vector<std::uint64_t> target{ 0xf1 };
	const auto base = edt::override_edit::find_base_node(*assembler, owner, target, scene.world_tag(2));
	BOOST_REQUIRE(base.has_value());
	const json::object shown = edt::override_edit::effective_component(owner, target, "camera_desc",
		edt::override_edit::component_json(base->components.at("camera_desc")));
	entt::registry reg;
	const entt::entity spawned = reg.create();
	scn::spawn_world(*assembler, reg, spawned, scene.world_descs[2], "w2", scene.world_tag(2));
	const entt::entity live = scn::node_index::get(reg).find(std::vector<std::uint64_t>{ 0xd1, 0xf1 });
	BOOST_REQUIRE(reg.valid(live));
	const auto& camera = reg.get<scn::camera_component>(live);
	BOOST_TEST(camera.fov == 55.0f);
	BOOST_TEST(camera.near_distance == 0.5f);
	BOOST_TEST(shown.at("fov").to_number<float>() == camera.fov);
	BOOST_TEST(shown.at("near_distance").to_number<float>() == camera.near_distance);
	const glm::mat4& local = reg.get<scn::local_transform>(live).local;
	BOOST_TEST(local[3].y == 5.0f);
	BOOST_TEST(local[0].x == 2.0f);

	const std::string after = written();
	BOOST_REQUIRE(scene.undo());
	BOOST_REQUIRE(scene.undo());
	BOOST_TEST(written() == before);
	BOOST_REQUIRE(scene.redo());
	BOOST_REQUIRE(scene.redo());
	BOOST_TEST(written() == after);
}

// A record of the world may instantiate the prefab its instance node instantiates: the editor expands the node with the
// world's file open, as the spawn of the world does (#993).
BOOST_AUTO_TEST_CASE(a_record_of_the_world_that_instantiates_the_instances_prefab_again_is_listed_and_edited)
{
	put("leaf.prefab.desc", R"({"__type":"prefab_desc","__version":5,"children":[{"__id":"00000000000000f1","name":"tip"}]})");
	const res::tag file = put("w2.desc", R"({"__type":"world_desc","__version":5,"name":"w2","systems":[],"children":[
		{"__id":"00000000000000d1","name":"N","components":{"ref":"memory://t/leaf.prefab.desc"},"overrides":[
			{"op":"add_node","target":[],"value":{"__id":"00000000000000d2","name":"A",
				"components":{"ref":"memory://t/leaf.prefab.desc"}}}]}]})");
	auto world = load<scn::world_desc>(file);
	BOOST_REQUIRE(world);
	pump();
	scene.world_descs.push_back(*world);
	scene.world_names.emplace_back("w2");
	scene.world_tags.push_back(world->get_tag());
	BOOST_REQUIRE(scene.world_tag(2) == file);
	scene.active_world_idx = 2;
	scene.reset_history();
	const prefab_node& owner = *child(root(2), 0xd1);

	edt::override_edit::view_cache cache(services, scene);
	const auto listed = cache.children(owner, std::span<const std::uint64_t>{});
	BOOST_REQUIRE(listed->size() == 2u);
	BOOST_TEST((*listed)[1].node.node_id == 0xd2u);
	BOOST_TEST((*listed)[1].has_children);
	const auto below = cache.children(owner, std::vector<std::uint64_t>{ 0xd2 });
	BOOST_REQUIRE(below->size() == 1u);
	BOOST_TEST((*below)[0].node.name == "tip");

	const std::string tip = ref({ "00000000000000d1", "00000000000000d2", "00000000000000f1" }, "w2");
	const auto moved = call("transform.set", R"({"ref":)" + tip + R"(,"position":[0,3,0]})");
	BOOST_REQUIRE_MESSAGE(moved.ok, moved.error);
	BOOST_TEST(std::ranges::any_of(owner.overrides, [](const scn::override_record& r) {
		return r.target == std::vector<std::uint64_t>{ 0xd2, 0xf1 };
	}));

	// Without the file the record is read as the prefab's own and refused: there is no node below it.
	scene.world_tags.back() = res::tag{};
	const auto refused = call("transform.set", R"({"ref":)" + tip + R"(,"position":[0,4,0]})");
	BOOST_TEST(!refused.ok);
	BOOST_TEST(refused.code == cmd::codes::not_found);
}

BOOST_AUTO_TEST_CASE(a_node_that_instantiates_no_prefab_has_no_stale_records)
{
	edt::override_edit::view_cache cache(services, scene);

	BOOST_TEST(cache.stale(*child(root(), 0xa4))->empty());
}

BOOST_AUTO_TEST_CASE(a_record_turns_stale_when_the_prefab_file_changes_under_an_unchanged_level)
{
	scene.active_world_idx = 1;
	auto& inst = const_cast<prefab_node&>(*child(root(1), 0xe1));
	inst.overrides.push_back(scn::override_record{ .target = { 0xc1 }, .component = "camera_desc", .path = "/fov", .value = 55 });
	edt::override_edit::view_cache cache(services, scene);
	BOOST_REQUIRE(cache.stale(inst)->empty());

	rs->store(rig, test_util::to_bytes(R"({"__type":"prefab_desc","__version":5,"children":[]})"));
	rs->evict_cached(rig);
	pump();

	const auto stale = cache.stale(inst);
	BOOST_REQUIRE(stale->size() == 1u);
	BOOST_TEST(stale->front().index == 0u);
}

BOOST_AUTO_TEST_CASE(whole_component_records_and_array_indexes_are_judged_by_their_fields_not_dropped_from_stale)
{
	scene.active_world_idx = 1;
	auto& inst = const_cast<prefab_node&>(*child(root(1), 0xe1));
	const auto record = [](const char* path, boost::json::value value) {
		return scn::override_record{ .target = { 0xc1 }, .component = "camera_desc", .path = path, .value = std::move(value) };
	};
	inst.overrides.push_back(record("", boost::json::object{ { "nonexistent_field", 1 } }));
	inst.overrides.push_back(record("", boost::json::object{ { "fov", 50 } }));
	inst.overrides.push_back(record("/fov/0", 1));
	inst.overrides.push_back(record("/nonexistent_field", 1));
	edt::override_edit::view_cache cache(services, scene);

	const auto stale = cache.stale(inst);

	std::vector<std::size_t> indices;
	for (const auto& entry : *stale) indices.push_back(entry.index);
	BOOST_TEST((indices == std::vector<std::size_t>{ 0, 3 }));
}

// Review of #1310: Clear stale overrides leaves a record the steps of its type cannot follow; it may still work as written.
BOOST_AUTO_TEST_CASE(a_record_through_an_index_after_a_type_version_bump_is_stale_but_kept_on_clear)
{
	scene.active_world_idx = 1;
	auto& inst = const_cast<prefab_node&>(*child(root(1), 0xe1));
	BOOST_REQUIRE(descs->current_version("camera_desc") > 1);
	inst.overrides.push_back(scn::override_record{ .target = { 0xc1 }, .component = "camera_desc", .path = "/fov/0", .value = 1,
		.type_version = 1 });
	edt::override_edit::view_cache cache(services, scene);

	const auto stale = cache.stale(inst);
	BOOST_REQUIRE(stale->size() == 1u);
	BOOST_TEST(stale->front().keep_on_clear);
}

BOOST_AUTO_TEST_CASE(resetting_the_history_after_an_apply_leaves_nothing_to_undo)
{
	BOOST_REQUIRE(call("scene.node.rename", R"({"ref":)" + ref({ "00000000000000a4" }) + R"(,"name":"Renamed"})").ok);
	BOOST_REQUIRE(scene.next_undo_entry().has_value());

	scene.reset_history();

	BOOST_TEST(!scene.next_undo_entry().has_value());
}

BOOST_AUTO_TEST_CASE(a_script_is_not_held_back_by_a_gesture)
{
	gesture = true;
	BOOST_TEST(call("scene.node.rename", R"({"ref":)" + ref({ "00000000000000a4" }) + R"(,"name":"Box"})", cmd::origin::test()).ok);
}

BOOST_AUTO_TEST_CASE(a_copy_of_a_long_name_stays_a_valid_name)
{
	const std::string crate = ref({ "00000000000000a3" });
	// 255 bytes of two-byte characters and one 'x': the cut must not split a character.
	std::string json_name = "x";
	for (int i = 0; i < 127; ++i) json_name += "\\u044f";
	BOOST_REQUIRE(call("scene.node.rename", R"({"ref":)" + crate + R"(,"name":")" + json_name + R"("})").ok);
	BOOST_REQUIRE(child(root(), 0xa3)->name.size() == 255u);

	BOOST_REQUIRE(call("scene.node.duplicate", R"({"ref":)" + crate + "}").ok);
	BOOST_REQUIRE(call("scene.node.duplicate", R"({"ref":)" + crate + "}").ok);
	for (const auto& node : root().children) {
		BOOST_TEST_CONTEXT(node.name.size()) {
			BOOST_TEST(node.name.size() <= 256u);
			BOOST_TEST(!node.name.empty());
			// Whole characters only: no name ends inside a two-byte sequence.
			const std::size_t before_ascii = node.name.find_last_not_of("_copy0123456789");
			if (node.name.size() > 200 && before_ascii != std::string::npos) {
				BOOST_TEST((static_cast<unsigned char>(node.name[before_ascii]) & 0xC0) == 0x80u);
			}
		}
	}
	BOOST_TEST(root().children[2].name.ends_with("_copy_1"));
	BOOST_TEST(root().children[3].name.ends_with("_copy"));
}

BOOST_AUTO_TEST_CASE(a_utf8_name_is_a_name)
{
	BOOST_REQUIRE(call("scene.node.rename", R"({"ref":)" + ref({ "00000000000000a4" }) + R"(,"name":"Ящик"})").ok);
	BOOST_TEST(child(root(), 0xa4)->name == std::string(json::parse(R"("Ящик")").as_string()));
}

BOOST_AUTO_TEST_CASE(the_same_index_under_another_parent_is_a_move)
{
	const auto moved = call("scene.node.reparent", R"({"ref":)" + ref({ "00000000000000a3", "00000000000000b1" }) + R"(,"parent":)" + ref({}) + R"(,"index":0})");
	BOOST_REQUIRE_MESSAGE(moved.ok, moved.error);
	BOOST_TEST(!moved.value.as_object().contains("unchanged"));
	BOOST_TEST(root().children[0].node_id == 0xb1u);
	BOOST_TEST(child(root(), 0xa3)->children.empty());
}

// #720: mesh_node_desc has a schema, so an agent hides a mesh with component.set like any other field, on a node of the
// scene and inside a prefab instance.
BOOST_AUTO_TEST_CASE(an_agent_hides_a_mesh_with_component_set)
{
	const std::string crate = ref({ "00000000000000a4" });
	BOOST_REQUIRE(call("component.add", R"({"ref":)" + crate
		+ R"(,"key":"mesh","type":"mesh_node_desc","fields":{"vx_end":3,"ind_end":3}})").ok);
	const auto hide = call("component.set", R"({"ref":)" + crate + R"(,"key":"mesh","patch":{"visible":false}})");
	BOOST_REQUIRE_MESSAGE(hide.ok, hide.error);
	BOOST_TEST(child(root(), 0xa4)->components.at("mesh").overrides.at("visible").as_bool() == false);
	BOOST_TEST(call("component.set", R"({"ref":)" + crate + R"(,"key":"mesh","patch":{"visible":"no"}})").code
		== cmd::codes::invalid_args);
	BOOST_TEST(call("component.set", R"({"ref":)" + crate + R"(,"key":"mesh","patch":{"colour":1}})").code
		== cmd::codes::invalid_args);

	const std::string eye = ref({ "00000000000000e1", "00000000000000c1" }, "w1");
	const auto inside = call("component.set", R"({"ref":)" + eye + R"(,"key":"mesh","patch":{"visible":false}})");
	BOOST_REQUIRE_MESSAGE(inside.ok, inside.error);
	const prefab_node& inst = *child(root(1), 0xe1);
	BOOST_TEST(std::ranges::any_of(inst.overrides, [](const scn::override_record& r) {
		return r.component == "mesh" && r.value.is_object() && r.value.as_object().contains("visible"); }));
}

// #697 at component.set (#720): a tag field of any type with a schema may name res://, engine:// or memory://, never a
// protocol of the player's, the editor's or the project's own files; the shape alone used to pass.
BOOST_AUTO_TEST_CASE(a_tag_field_refuses_a_reference_a_desc_may_not_hold)
{
	const std::string crate = ref({ "00000000000000a4" });
	BOOST_REQUIRE(call("component.add", R"({"ref":)" + crate
		+ R"(,"key":"mesh","type":"mesh_node_desc","fields":{"vx_end":3,"ind_end":3}})").ok);
	for (const char* bad : { "user://saves/x.desc", "cache://x.desc", "edt://x.desc", "code://x.desc" }) {
		BOOST_TEST_CONTEXT(bad) {
			const auto geometry = call("component.set", R"({"ref":)" + crate + R"(,"key":"mesh","patch":{"geometry":")" + bad + R"("}})");
			BOOST_TEST(geometry.code == cmd::codes::invalid_args);
			BOOST_TEST(geometry.error.find("geometry") != std::string::npos);
			BOOST_TEST(call("component.set", R"({"ref":)" + crate + R"(,"key":"mesh","patch":{"material":")" + bad + R"("}})").code
				== cmd::codes::invalid_args);
		}
	}
	BOOST_TEST(call("component.set", R"({"ref":)" + crate + R"(,"key":"mesh","patch":{"material":"no_protocol.desc"}})").code
		== cmd::codes::invalid_args);
	BOOST_TEST(!child(root(), 0xa4)->components.at("mesh").overrides.contains("geometry"));

	// What a desc may hold passes: whether the file is there is the pre-Play check's to say.
	const auto fine = call("component.set", R"({"ref":)" + crate
		+ R"(,"key":"mesh","patch":{"geometry":"res://not/there.geom.desc","material":"engine://materials/default.mat.desc"}})");
	BOOST_REQUIRE_MESSAGE(fine.ok, fine.error);

	// The rule is the same for every type with a schema: the sky's material, a component added with the field.
	BOOST_TEST(call("component.add", R"({"ref":)" + crate
		+ R"(,"key":"sky","type":"skybox_desc","fields":{"material":"user://sky.mat.desc"}})").code == cmd::codes::invalid_args);
	BOOST_TEST(!child(root(), 0xa4)->components.contains("sky"));
}

// Nested references follow #697 too: a tag inside a structure and inside an array of structures, named by its full path.
BOOST_AUTO_TEST_CASE(a_tag_inside_a_structure_or_an_array_of_them_is_checked)
{
	BOOST_REQUIRE(descs->register_schema(desc::parse_type_schema(json::parse(R"({"name":"probe.slot","kind":"struct",
		"fields":[{"name":"icon","kind":"res_tag","default":""}]})").as_object())));
	BOOST_REQUIRE(descs->register_schema(desc::parse_type_schema(json::parse(R"({"name":"probe.refs","kind":"component",
		"fields":[{"name":"slot","kind":"structure","ref_type":"probe.slot"},
			{"name":"slots","kind":"array","element":"structure","ref_type":"probe.slot"}]})").as_object(), &descs->schemas())));
	const std::string crate = ref({ "00000000000000a4" });
	const auto added = call("component.add", R"({"ref":)" + crate + R"(,"key":"refs","type":"probe.refs"})");
	BOOST_REQUIRE_MESSAGE(added.ok, added.error);

	const auto in_structure = call("component.set", R"({"ref":)" + crate + R"(,"key":"refs","patch":{"slot":{"icon":"user://x.png"}}})");
	BOOST_TEST(in_structure.code == cmd::codes::invalid_args);
	BOOST_CHECK_MESSAGE(in_structure.error.find("slot/icon") != std::string::npos, in_structure.error);

	const auto in_array = call("component.set", R"({"ref":)" + crate
		+ R"(,"key":"refs","patch":{"slots":[{"icon":"res://a.png"},{"icon":"cache://b.png"}]}})");
	BOOST_TEST(in_array.code == cmd::codes::invalid_args);
	BOOST_CHECK_MESSAGE(in_array.error.find("slots/1/icon") != std::string::npos, in_array.error);
	BOOST_TEST(!child(root(), 0xa4)->components.at("refs").overrides.contains("slots"));

	const auto fine = call("component.set", R"({"ref":)" + crate
		+ R"(,"key":"refs","patch":{"slot":{"icon":"res://ok.png"},"slots":[{"icon":"engine://ok.png"}]}})");
	BOOST_CHECK_MESSAGE(fine.ok, fine.error);
}

// EPIC-79 PR5 (#1068): a binary_ref field is a range of a mesh's binary file, written only by saving the mesh. MCP never
// sets or clears it; the other fields of the component stay editable. No structure holds one (the schema refuses it).
BOOST_AUTO_TEST_CASE(a_blob_field_is_never_changed_by_mcp)
{
	BOOST_REQUIRE(descs->register_schema(desc::parse_type_schema(json::parse(R"({"name":"probe.blob","kind":"component",
		"fields":[{"name":"vertices","kind":"binary_ref"},{"name":"note","kind":"string"}]})").as_object(), &descs->schemas())));
	const std::string crate = ref({ "00000000000000a4" });
	const std::string range = R"({"offset":16,"size":12,"layout":"f32x3","sha256":"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"})";
	const auto with_blob = call("component.add", R"({"ref":)" + crate + R"(,"key":"blob","type":"probe.blob","fields":{"vertices":)" + range + "}}");
	BOOST_TEST(with_blob.code == cmd::codes::invalid_args);
	BOOST_REQUIRE(call("component.add", R"({"ref":)" + crate + R"(,"key":"blob","type":"probe.blob","fields":{"note":"a"}})").ok);
	const auto before = scene.generation();

	for (const std::string& patch : { R"({"vertices":)" + range + "}", std::string(R"({"vertices":{"size":4}})"),
			std::string(R"({"vertices":null})") }) {
		BOOST_TEST_CONTEXT(patch) {
			const auto refused = call("component.set", R"({"ref":)" + crate + R"(,"key":"blob","patch":)" + patch + "}");
			BOOST_TEST(refused.code == cmd::codes::invalid_args);
			BOOST_CHECK_MESSAGE(refused.error.find("written only by saving the mesh") != std::string::npos, refused.error);
		}
	}
	BOOST_TEST(scene.generation() == before);
	BOOST_CHECK(call("component.set", R"({"ref":)" + crate + R"(,"key":"blob","patch":{"note":"b"}})").ok);
}

namespace {

// A component with a map of tags: every value is a reference, so each one follows #697.
class tag_map_component : public desc::schema_desc<tag_map_component, desc::schema_kind::component>
{
public:
	static constexpr std::string_view __type = "probe.tag_map";

	std::map<std::string, res::tag> icons;

	BOOST_DESCRIBE_CLASS(tag_map_component, (), (icons), (), ())
};

}

BOOST_AUTO_TEST_CASE(a_tag_inside_a_map_is_checked_by_its_key)
{
	descs->register_component_desc<tag_map_component>("probe.tag_map");
	const std::string crate = ref({ "00000000000000a4" });
	const auto added = call("component.add", R"({"ref":)" + crate + R"(,"key":"tag_map","type":"probe.tag_map"})");
	BOOST_REQUIRE_MESSAGE(added.ok, added.error);

	const auto refused = call("component.set", R"({"ref":)" + crate + R"(,"key":"tag_map","patch":{"icons":{"a":"res://ok.png","b/c":"user://x.png"}}})");
	BOOST_TEST(refused.code == cmd::codes::invalid_args);
	BOOST_CHECK_MESSAGE(refused.error.find("icons/b~1c") != std::string::npos, refused.error);
	BOOST_TEST(!child(root(), 0xa4)->components.at("tag_map").overrides.contains("icons"));

	const auto fine = call("component.set", R"({"ref":)" + crate + R"(,"key":"tag_map","patch":{"icons":{"a":"res://ok.png"}}})");
	BOOST_CHECK_MESSAGE(fine.ok, fine.error);
}

// An inline desc is read with its __parent and its own references: each follows #697, by the schema of its __type. A type
// without a schema cannot be checked and is refused.
BOOST_AUTO_TEST_CASE(an_inline_desc_is_checked_by_the_schema_of_its_type)
{
	const std::string crate = ref({ "00000000000000a4" });
	BOOST_REQUIRE(call("component.add", R"({"ref":)" + crate
		+ R"(,"key":"mesh","type":"mesh_node_desc","fields":{"vx_end":3,"ind_end":3}})").ok);
	const auto material = [&](const std::string& inline_desc) {
		return call("component.set", R"({"ref":)" + crate + R"(,"key":"mesh","patch":{"material":)" + inline_desc + "}}");
	};

	const auto parent = material(R"({"__type":"material_desc","__parent":"user://m.desc"})");
	BOOST_TEST(parent.code == cmd::codes::invalid_args);
	BOOST_CHECK_MESSAGE(parent.error.find("material/__parent") != std::string::npos, parent.error);

	const auto texture = material(R"({"__type":"material_desc","samplers":["res://t.png","user://saves/t.png"]})");
	BOOST_TEST(texture.code == cmd::codes::invalid_args);
	BOOST_CHECK_MESSAGE(texture.error.find("material/samplers/1") != std::string::npos, texture.error);

	// Backslashes are what res::tag turns into the separator: the tag is judged as it would be loaded.
	const auto backslashed = material(R"({"__type":"material_desc","samplers":["user:\\\\x.png"]})");
	BOOST_TEST(backslashed.code == cmd::codes::invalid_args);
	BOOST_CHECK_MESSAGE(backslashed.error.find("material/samplers/0") != std::string::npos, backslashed.error);

	BOOST_TEST(material(R"({"__type":"no_such_desc"})").code == cmd::codes::invalid_args);
	BOOST_TEST(!child(root(), 0xa4)->components.at("mesh").overrides.contains("material"));

	const auto fine = material(R"({"__type":"material_desc","__parent":"res://base_material.desc","samplers":["res://t.png",null]})");
	BOOST_CHECK_MESSAGE(fine.ok, fine.error);
}

// EPIC-79 (#1068, review of #1173): an inline geometry or editable mesh, or any desc holding a binary_ref, is refused in a
// scene edit wherever it sits: mesh data is written by the editor with its binary file.
BOOST_AUTO_TEST_CASE(an_inline_mesh_is_refused_in_every_scene_edit)
{
	const std::string crate = ref({ "00000000000000a4" });
	const std::string geometry = R"({"__type":"geometry_desc","layout":{"position":"vec3"},"indices":[0,1,2],"vertices":[0,0,0,0]})";
	const auto refused = [](const cmd::result& result, std::string_view at) {
		BOOST_TEST(result.code == cmd::codes::invalid_args);
		BOOST_CHECK_MESSAGE(result.error.find("mesh data is written by the editor") != std::string::npos, result.error);
		BOOST_CHECK_MESSAGE(result.error.find(at) != std::string::npos, result.error);
	};

	refused(call("component.add", R"({"ref":)" + crate + R"(,"key":"mesh","type":"mesh_node_desc","fields":{"geometry":)" + geometry + "}}"),
		"geometry");
	refused(call("scene.node.create", R"({"parent":)" + ref({}) + R"(,"name":"Probe","components":{"mesh":{"type":"mesh_node_desc",
		"fields":{"geometry":)" + geometry + "}}}}"), "geometry");
	BOOST_REQUIRE(call("component.add", R"({"ref":)" + crate
		+ R"(,"key":"mesh","type":"mesh_node_desc","fields":{"vx_end":3,"ind_end":3}})").ok);
	const auto before = scene.generation();
	refused(call("component.set", R"({"ref":)" + crate + R"(,"key":"mesh","patch":{"geometry":)" + geometry + "}}"), "geometry");
	refused(call("component.set", R"({"ref":)" + crate + R"(,"key":"mesh","patch":{"material":{"__type":"poly_mesh_desc"}}})"),
		"material");
	// Inside an inline desc of another type too.
	refused(call("component.set", R"({"ref":)" + crate + R"(,"key":"mesh","patch":{"material":{"__type":"mesh_node_desc","geometry":)"
		+ geometry + "}}}"), "material/geometry");
	BOOST_REQUIRE(descs->register_schema(desc::parse_type_schema(json::parse(R"({"name":"probe.blob_mesh",
		"fields":[{"name":"vertices","kind":"binary_ref"}]})").as_object())));
	refused(call("component.set", R"({"ref":)" + crate + R"(,"key":"mesh","patch":{"material":{"__type":"probe.blob_mesh"}}})"),
		"probe.blob_mesh");

	// A partial patch without __type takes the type of the inline desc the component already holds.
	auto& node = *const_cast<prefab_node*>(child(root(), 0xa4));
	node.components.at("mesh").overrides["geometry"] = json::parse(geometry);
	refused(call("component.set", R"({"ref":)" + crate + R"(,"key":"mesh","patch":{"geometry":{"vertices":[1,1,1,1]}}})"), "geometry");
	BOOST_TEST(node.components.at("mesh").overrides.at("geometry").as_object().at("vertices").as_array().at(0).as_int64() == 0);
	BOOST_TEST(scene.generation() == before);
}

// #1180: a custom field's codec may load an inline desc from its value (an animation clip, a prefab node's components).
// An object with a __type there is no mesh either, and one of a type with a schema is checked by that schema.
BOOST_AUTO_TEST_CASE(an_inline_desc_inside_a_custom_value_is_checked_too)
{
	const std::string crate = ref({ "00000000000000a4" });
	BOOST_REQUIRE(call("component.add", R"({"ref":)" + crate
		+ R"(,"key":"mesh","type":"mesh_node_desc","fields":{"vx_end":3,"ind_end":3}})").ok);
	const auto samplers = [&](const std::string& items) {
		return call("component.set", R"({"ref":)" + crate + R"(,"key":"mesh","patch":{"material":{"__type":"material_desc","samplers":[)"
			+ items + "]}}}");
	};

	const auto mesh = samplers(R"({"__type":"geometry_desc","layout":{"position":"vec3"},"indices":[0,1,2],"vertices":[0,0,0,0]})");
	BOOST_TEST(mesh.code == cmd::codes::invalid_args);
	BOOST_CHECK_MESSAGE(mesh.error.find("mesh data is written by the editor") != std::string::npos, mesh.error);
	BOOST_CHECK_MESSAGE(mesh.error.find("material/samplers/0") != std::string::npos, mesh.error);

	const auto nested = samplers(R"({"wrapped":{"__type":"poly_mesh_desc"}})");
	BOOST_TEST(nested.code == cmd::codes::invalid_args);
	BOOST_CHECK_MESSAGE(nested.error.find("material/samplers/0/wrapped") != std::string::npos, nested.error);

	// An inline desc there is held to the rule of one in a desc_ref field: a type without a schema cannot be checked.
	const auto unknown = samplers(R"("res://t.png",[{"__type":"no_such_desc"}])");
	BOOST_TEST(unknown.code == cmd::codes::invalid_args);
	BOOST_CHECK_MESSAGE(unknown.error.find("material/samplers/1/0") != std::string::npos, unknown.error);
	BOOST_CHECK_MESSAGE(unknown.error.find("without a schema") != std::string::npos, unknown.error);

	const auto parent = samplers(R"({"__type":"material_desc","__parent":"user://m.desc"})");
	BOOST_TEST(parent.code == cmd::codes::invalid_args);
	BOOST_CHECK_MESSAGE(parent.error.find("material/samplers/0/__parent") != std::string::npos, parent.error);
	BOOST_TEST(!child(root(), 0xa4)->components.at("mesh").overrides.contains("material"));

	const auto fine = samplers(R"("res://t.png",{"__type":"material_desc","__parent":"res://base_material.desc"})");
	BOOST_CHECK_MESSAGE(fine.ok, fine.error);
}

// #740: a partial patch of an inline material may leave out its __type: the type comes from the component as the patch
// leaves it, and the material's references are checked by that schema. Over a tag there is no type to take.
BOOST_AUTO_TEST_CASE(a_partial_patch_of_an_inline_desc_takes_its_type_from_the_component)
{
	const std::string crate = ref({ "00000000000000a4" });
	BOOST_REQUIRE(call("component.add", R"({"ref":)" + crate
		+ R"(,"key":"mesh","type":"mesh_node_desc","fields":{"vx_end":3,"ind_end":3}})").ok);
	const auto set = [&](const std::string& patch) {
		return call("component.set", R"({"ref":)" + crate + R"(,"key":"mesh","patch":)" + patch + "}");
	};
	const auto inline_material = set(R"({"material":{"__type":"material_desc","__parent":"res://base_material.desc"}})");
	BOOST_REQUIRE_MESSAGE(inline_material.ok, inline_material.error);

	const auto texture = set(R"({"material":{"samplers":["res://t.png"]}})");
	BOOST_CHECK_MESSAGE(texture.ok, texture.error);
	const auto& material = child(root(), 0xa4)->components.at("mesh").overrides.at("material").as_object();
	BOOST_TEST(material.at("__type").as_string() == "material_desc");
	BOOST_TEST(material.at("samplers").as_array().size() == 1u);

	const auto refused = set(R"({"material":{"samplers":["user://saves/t.png"]}})");
	BOOST_TEST(refused.code == cmd::codes::invalid_args);
	BOOST_CHECK_MESSAGE(refused.error.find("material/samplers/0") != std::string::npos, refused.error);
	const auto& kept = child(root(), 0xa4)->components.at("mesh").overrides.at("material").as_object();
	BOOST_TEST(kept.at("samplers").as_array().at(0).as_string() == "res://t.png");

	BOOST_REQUIRE(set(R"({"material":"res://materials/red.mat.desc"})").ok);
	BOOST_TEST(set(R"({"material":{"samplers":["res://t.png"]}})").code == cmd::codes::invalid_args);
	BOOST_TEST(child(root(), 0xa4)->components.at("mesh").overrides.at("material").as_string() == "res://materials/red.mat.desc");
}

// #773: a {guid, path} reference in a tag field is held to #697 where it leads; it is no inline desc, and an object that
// is not a good reference is refused with the reason. Without an asset index the path is what leads.
BOOST_AUTO_TEST_CASE(a_reference_object_follows_the_rule_of_a_tag)
{
	const std::string crate = ref({ "00000000000000a4" });
	BOOST_REQUIRE(call("component.add", R"({"ref":)" + crate
		+ R"(,"key":"mesh","type":"mesh_node_desc","fields":{"vx_end":3,"ind_end":3}})").ok);
	const auto set = [&](const std::string& patch) {
		return call("component.set", R"({"ref":)" + crate + R"(,"key":"mesh","patch":)" + patch + "}");
	};
	const std::string guid = R"("guid":"3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f")";

	const auto fine = set(R"({"geometry":{)" + guid + R"(,"path":"res://g.geom.desc"},"material":{)" + guid + R"(,"path":"res://m.desc"}})");
	BOOST_REQUIRE_MESSAGE(fine.ok, fine.error);
	BOOST_TEST(child(root(), 0xa4)->components.at("mesh").overrides.at("material").as_object().at("path").as_string() == "res://m.desc");

	for (const std::string& bad : {
		std::string(R"({"material":{)") + guid + R"(,"path":"user://saves/m.desc"}})",
		std::string(R"({"geometry":{)") + guid + R"(,"path":"res://g.geom.desc","extra":1}})",
		std::string(R"({"geometry":{"guid":"00000000-0000-0000-0000-000000000000"}})"),
		std::string(R"({"material":{"samplers":["res://t.png"]}})") }) {
		BOOST_TEST_CONTEXT(bad) {
			const auto refused = set(bad);
			BOOST_TEST(refused.code == cmd::codes::invalid_args);
		}
	}
	BOOST_TEST(child(root(), 0xa4)->components.at("mesh").overrides.at("material").as_object().at("path").as_string() == "res://m.desc");
}

namespace {

// An asset index that knows where some IDs are and keys no tag by an ID, so no cache entry moves.
struct paths_index final : res::asset_index
{
	std::map<res::asset_id, res::tag> paths;
	std::optional<res::asset_id> id_of(const res::tag&) const override { return std::nullopt; }
	std::optional<res::tag> path_of(const res::asset_id& id) const override
	{
		const auto found = paths.find(id);
		return found == paths.end() ? std::nullopt : std::optional{ found->second };
	}
};

}

// #773: a reference the patch gives a reference field replaces the value whole. Merged into an inline desc it would keep
// the __type (the old inline desc would load), merged into another reference it would keep the old guid.
BOOST_AUTO_TEST_CASE(a_reference_in_a_patch_replaces_the_value_whole)
{
	const std::string crate = ref({ "00000000000000a4" });
	BOOST_REQUIRE(call("component.add", R"({"ref":)" + crate
		+ R"(,"key":"mesh","type":"mesh_node_desc","fields":{"vx_end":3,"ind_end":3}})").ok);
	const auto set = [&](const std::string& at, const std::string& patch) {
		return call("component.set", R"({"ref":)" + at + R"(,"key":"mesh","patch":)" + patch + "}");
	};
	const json::value reference = json::parse(R"({"guid":"3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f","path":"res://m.desc"})");
	const std::string as_patch = R"({"material":)" + json::serialize(reference) + "}";

	BOOST_REQUIRE(set(crate, R"({"material":{"__type":"material_desc","__parent":"res://base_material.desc"}})").ok);
	const auto over_inline = set(crate, as_patch);
	BOOST_REQUIRE_MESSAGE(over_inline.ok, over_inline.error);
	BOOST_TEST(child(root(), 0xa4)->components.at("mesh").overrides.at("material") == reference);

	const auto new_path = set(crate, R"({"material":{"path":"res://n.desc"}})");
	BOOST_REQUIRE_MESSAGE(new_path.ok, new_path.error);
	BOOST_TEST(child(root(), 0xa4)->components.at("mesh").overrides.at("material") == json::parse(R"({"path":"res://n.desc"})"));

	// Inside a prefab instance the reference is a record of its own that sets the field whole, after the component's.
	const std::string eye = ref({ "00000000000000e1", "00000000000000c1" }, "w1");
	BOOST_REQUIRE(set(eye, R"({"material":{"__type":"material_desc","__parent":"res://base_material.desc"}})").ok);
	const auto inside = set(eye, as_patch);
	BOOST_REQUIRE_MESSAGE(inside.ok, inside.error);
	const auto records_of = [&] {
		std::vector<scn::override_record> out;
		for (const scn::override_record& r : child(root(1), 0xe1)->overrides) {
			if (r.component == "mesh") out.push_back(r);
		}
		return out;
	};
	const auto whole = [](const std::vector<scn::override_record>& records, const json::value& value) {
		return std::ranges::any_of(records, [&](const scn::override_record& r) { return r.path == "/material" && r.value == value; });
	};
	const auto merged_material = [](const std::vector<scn::override_record>& records) {
		return std::ranges::any_of(records, [](const scn::override_record& r) {
			return r.path.empty() && r.value.is_object() && r.value.as_object().contains("material"); });
	};
	BOOST_TEST(whole(records_of(), reference));
	BOOST_TEST(!merged_material(records_of()));

	BOOST_REQUIRE(set(eye, R"({"material":{"path":"res://n.desc"}})").ok);
	BOOST_TEST(whole(records_of(), json::parse(R"({"path":"res://n.desc"})")));
	BOOST_TEST(!merged_material(records_of()));
	// An edit of another field keeps the reference a record of its own.
	BOOST_REQUIRE(set(eye, R"({"visible":false})").ok);
	BOOST_TEST(whole(records_of(), json::parse(R"({"path":"res://n.desc"})")));
	BOOST_TEST(!merged_material(records_of()));

	// The Inspector writes an instance's component through write_component with the component's schema: the same.
	namespace oe = edt::override_edit;
	const auto instance = std::ranges::find_if(root(1).children, [](const prefab_node& node) { return node.node_id == 0xe1u; });
	BOOST_REQUIRE(instance != root(1).children.end());
	prefab_node& owner = *instance;
	const std::vector<std::uint64_t> target{ 0xc1 };
	const auto base_node = oe::find_base_node(*assembler, owner, target, res::tag{});
	BOOST_REQUIRE(base_node.has_value());
	const json::object base_json = oe::component_json(base_node->components.at("mesh"));
	json::object edited = oe::effective_component(owner, target, "mesh", base_json);
	edited["visible"] = true;
	oe::write_component(owner, target, "mesh", base_json, edited, descs.get(), descs->find_schema("mesh_node_desc"));
	BOOST_TEST(whole(records_of(), json::parse(R"({"path":"res://n.desc"})")));
	BOOST_TEST(!merged_material(records_of()));

	// The other way: an inline desc where a reference was replaces it whole, on a node and in the records of an instance.
	const json::value inline_material = json::parse(R"({"__type":"material_desc","__parent":"res://base_material.desc"})");
	BOOST_REQUIRE(set(crate, R"({"material":)" + json::serialize(inline_material) + "}").ok);
	BOOST_TEST(child(root(), 0xa4)->components.at("mesh").overrides.at("material") == inline_material);
	const json::object over_reference{ { "material", reference } };
	oe::write_component(owner, target, "mesh", over_reference, json::object{ { "material", inline_material } }, descs.get(),
		descs->find_schema("mesh_node_desc"));
	BOOST_TEST(whole(records_of(), inline_material));
	BOOST_TEST(!merged_material(records_of()));
}

// #773: inside a map of structures a reference replaces the value too, and the records of an instance set it whole.
BOOST_AUTO_TEST_CASE(a_reference_inside_a_map_of_structures_replaces_the_value_whole)
{
	BOOST_REQUIRE(descs->register_schema(desc::parse_type_schema(json::parse(R"({"name":"probe.icon_slot","kind":"struct",
		"fields":[{"name":"icon","kind":"res_tag","default":""}]})").as_object())));
	descs->register_component_desc<slot_map_component>("probe.slot_map");
	const std::string crate = ref({ "00000000000000a4" });
	const auto added = call("component.add", R"({"ref":)" + crate + R"(,"key":"slots","type":"probe.slot_map",)"
		+ R"("fields":{"slots":{"a":{"icon":{"guid":"3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f","path":"res://a.png"}}}}})");
	BOOST_REQUIRE_MESSAGE(added.ok, added.error);

	const auto moved = call("component.set", R"({"ref":)" + crate + R"(,"key":"slots","patch":{"slots":{"a":{"icon":{"path":"res://b.png"}}}}})");
	BOOST_REQUIRE_MESSAGE(moved.ok, moved.error);
	const json::value overrides(child(root(), 0xa4)->components.at("slots").overrides);
	const json::value* icon = desc::json_pointer_get(overrides, "/slots/a/icon");
	BOOST_REQUIRE(icon);
	BOOST_TEST(*icon == json::parse(R"({"path":"res://b.png"})"));

	const desc::type_schema* schema = descs->find_schema("probe.slot_map");
	BOOST_REQUIRE(schema);
	const json::value base = json::parse(R"({"slots":{"a":{"icon":{"guid":"3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f","path":"res://a.png"}}}})");
	const json::value edited = json::parse(R"({"slots":{"a":{"icon":{"path":"res://b.png"}},"b":{"icon":"res://c.png"}}})");
	const std::vector<std::string> whole = edt::override_edit::whole_values(*descs, *schema, base, edited);
	BOOST_TEST((whole == std::vector<std::string>{ "/slots/a/icon" }));
}

// #773, #954: component.set checks the written path of a reference (a game without an asset index loads that one); a guid
// needs a path, and one the index holds must name the same file.
BOOST_AUTO_TEST_CASE(a_reference_is_checked_by_its_guid_and_its_written_path)
{
	const std::string crate = ref({ "00000000000000a4" });
	BOOST_REQUIRE(call("component.add", R"({"ref":)" + crate
		+ R"(,"key":"mesh","type":"mesh_node_desc","fields":{"vx_end":3,"ind_end":3}})").ok);
	const auto set = [&](const std::string& material) {
		return call("component.set", R"({"ref":)" + crate + R"(,"key":"mesh","patch":{"material":)" + material + "}}");
	};
	auto index = std::make_shared<paths_index>();
	index->paths.emplace(*res::asset_id_from_text("3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f"), res::tag{ "res://materials/moved.mat.desc" });
	rs->set_asset_index(index);
	const auto unknown = set(R"({"guid":"0b6c1d2e-3f40-4a51-8b62-7c83d94ea5f6"})");
	const auto written = set(R"({"guid":"3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f","path":"user://saves/m.desc"})");
	const auto moved = set(R"({"guid":"3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f","path":"res://materials/old.mat.desc"})");
	const auto known = set(R"({"guid":"3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f"})");
	const auto same = set(R"({"guid":"3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f","path":"res://materials/moved.mat.desc"})");
	const auto not_held = set(R"({"guid":"0b6c1d2e-3f40-4a51-8b62-7c83d94ea5f6","path":"res://materials/new.mat.desc"})");
	// #1947: the same rule for a reference inside a custom field, the samplers of a material written in the scene.
	const auto sampler = [&](const std::string& path) {
		return set(R"({"__type":"material_desc","samplers":[{"guid":"3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f","path":")" + path + R"("}]})");
	};
	const auto moved_sampler = sampler("res://materials/old.mat.desc");
	const auto same_sampler = sampler("res://materials/moved.mat.desc");
	const auto text_sampler = set(R"({"__type":"material_desc","samplers":["res://t.png"]})");
	rs->set_asset_index(nullptr);

	for (const cmd::result* alone : { &unknown, &known }) {
		BOOST_TEST(alone->code == cmd::codes::invalid_args);
		BOOST_CHECK_MESSAGE(alone->error.find("a \"guid\" alone is not accepted here") != std::string::npos, alone->error);
	}
	BOOST_TEST(written.code == cmd::codes::invalid_args);
	BOOST_CHECK_MESSAGE(written.error.find("name different files") == std::string::npos, "the bad path is named first: " + written.error);
	BOOST_TEST(moved.code == cmd::codes::invalid_args);
	BOOST_CHECK_MESSAGE(moved.error.find("name different files") != std::string::npos, moved.error);
	BOOST_CHECK_MESSAGE(same.ok, same.error);
	BOOST_CHECK_MESSAGE(not_held.ok, not_held.error);
	BOOST_TEST(moved_sampler.code == cmd::codes::invalid_args);
	BOOST_CHECK_MESSAGE(moved_sampler.error.find("name different files") != std::string::npos, moved_sampler.error);
	BOOST_CHECK_MESSAGE(moved_sampler.error.find("samplers/0") != std::string::npos, moved_sampler.error);
	BOOST_CHECK_MESSAGE(same_sampler.ok, same_sampler.error);
	BOOST_CHECK_MESSAGE(text_sampler.ok, text_sampler.error);
}

// #968: while the asset index is not complete an agent's guid is answered busy and the scene stays as it was, whatever an
// incomplete index would say of it; a value without a guid, a person's call and a form error are answered as before.
BOOST_AUTO_TEST_CASE(an_agents_guid_waits_for_the_asset_index)
{
	const std::string crate = ref({ "00000000000000a4" });
	BOOST_REQUIRE(call("component.add", R"({"ref":)" + crate
		+ R"(,"key":"mesh","type":"mesh_node_desc","fields":{"vx_end":3,"ind_end":3}})").ok);
	const auto set = [&](const std::string& material, cmd::origin from = cmd::origin::agent("s1")) {
		return call("component.set", R"({"ref":)" + crate + R"(,"key":"mesh","patch":{"material":)" + material + "}}", from);
	};
	const std::string elsewhere = R"({"guid":"3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f","path":"res://materials/old.mat.desc"})";
	const std::string same_file = R"({"guid":"3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f","path":"res://materials/moved.mat.desc"})";
	auto index = std::make_shared<paths_index>();
	index->paths.emplace(*res::asset_id_from_text("3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f"), res::tag{ "res://materials/moved.mat.desc" });
	rs->set_asset_index(index);
	index_pending = true;

	const std::uint64_t generation = scene.generation();
	const json::object overrides = child(root(), 0xa4)->components.at("mesh").overrides;
	const auto held = set(elsewhere);
	const auto held_same = set(same_file);
	const auto held_add = call("component.add", R"({"ref":)" + crate + R"(,"key":"other","type":"mesh_node_desc","fields":{"material":)" + same_file + "}}");
	const bool scene_kept = scene.generation() == generation && child(root(), 0xa4)->components.at("mesh").overrides == overrides
		&& !child(root(), 0xa4)->components.contains("other");
	const auto guid_alone = set(R"({"guid":"3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f"})");
	const auto bad_path = set(R"({"guid":"3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f","path":"user://saves/m.desc"})");
	const auto plain = set(R"("res://materials/plain.mat.desc")");
	const auto person = set(same_file, cmd::origin::ui());
	index_pending = false;
	const auto refused = set(elsewhere);
	rs->set_asset_index(nullptr);

	for (const cmd::result* busy : { &held, &held_same, &held_add }) {
		BOOST_TEST(busy->code == cmd::codes::busy);
		BOOST_CHECK_MESSAGE(busy->error.find("the asset index is still being built") != std::string::npos, busy->error);
	}
	BOOST_TEST(scene_kept);
	BOOST_TEST(guid_alone.code == cmd::codes::invalid_args);
	BOOST_TEST(bad_path.code == cmd::codes::invalid_args);
	BOOST_CHECK_MESSAGE(plain.ok, plain.error);
	BOOST_CHECK_MESSAGE(person.ok, person.error);
	BOOST_TEST(refused.code == cmd::codes::invalid_args);
	BOOST_CHECK_MESSAGE(refused.error.find("name different files") != std::string::npos, refused.error);
}

// #773: an override record has no __type. The level writer reads its value by the schema of the component the instance
// has there, so a reference set on an instance is written as {guid, path} too: in a record of the field and in a record of
// the whole component.
BOOST_AUTO_TEST_CASE(a_reference_in_an_override_record_is_written_with_its_guid)
{
	const std::string eye = ref({ "00000000000000e1", "00000000000000c1" }, "w1");
	const auto set = [&](const std::string& patch) {
		return call("component.set", R"({"ref":)" + eye + R"(,"key":"mesh","patch":)" + patch + "}");
	};
	const auto geometry_set = set(R"({"geometry":"res://g.desc"})");
	BOOST_REQUIRE_MESSAGE(geometry_set.ok, geometry_set.error);
	const auto material_set = set(R"({"material":{"path":"res://m.desc"}})");
	BOOST_REQUIRE_MESSAGE(material_set.ok, material_set.error);

	const res::asset_id geometry = *res::asset_id_from_text("11111111-2222-4333-8444-555555555555");
	const res::asset_id material = *res::asset_id_from_text("66666666-7777-4888-9999-aaaaaaaaaaaa");
	auto index = std::make_shared<written_ids_index>();
	index->hold(geometry, "res://g.desc");
	index->hold(material, "res://m.desc");
	rs->set_asset_index(index);
	json::value level(scn::level_desc::build_json("l", scene.world_descs, *descs, ""));
	edt::override_edit::write_record_references(*descs, *assembler, scene.world_descs, scene.world_tags, level);
	rs->set_asset_index(nullptr);

	boost::system::error_code ec;
	const json::value* records = level.find_pointer("/worlds/1/children/0/overrides", ec);
	BOOST_REQUIRE(records);
	BOOST_REQUIRE(records->is_array());
	const auto record_at = [&](std::string_view path) -> const json::value* {
		for (const json::value& record : records->as_array()) {
			const json::value* component = record.as_object().if_contains("component");
			const json::value* at = record.as_object().if_contains("path");
			const bool same_component = component && component->is_string() && component->as_string() == "mesh";
			const bool same_path = at && at->is_string() && std::string_view(at->as_string().data(), at->as_string().size()) == path;
			if (same_component && same_path) return record.as_object().if_contains("value");
		}
		return nullptr;
	};
	const json::value* field_record = record_at("/material");
	const json::value* component_record = record_at("");
	BOOST_REQUIRE(field_record);
	BOOST_REQUIRE(component_record);
	BOOST_TEST(*field_record == json::value(json::object{ { "guid", res::to_text(material) }, { "path", "res://m.desc" } }));
	BOOST_TEST(component_record->at("geometry") == json::value(json::object{ { "guid", res::to_text(geometry) }, { "path", "res://g.desc" } }));
}

BOOST_AUTO_TEST_SUITE_END()
