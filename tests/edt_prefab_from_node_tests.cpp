#include "edt_prefab_preview_kinds.hpp"
#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "edt_override_edit.h"
#include "edt_prefab_document.h"
#include "edt_prefab_file_creator.h"
#include "edt_prefab_from_node.h"
#include "edt_scene_commands.h"
#include "edt_scene_document.h"
#include <snk/command/cmd_registry.h>
#include <snk/desc/desc_schema.h>
#include <snk/desc/desc_system.h>
#include <snk/editor/edt_document_manager.h>
#include <snk/editor/edt_editor_events.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/editor/edt_selection_service.h>
#include <snk/resource/resolvers/res_vfs_resolver.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_level_desc.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/scn_animated_trs.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_timeline_desc.h>
#include <snk/scene/scn_timeline_player.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <boost/json.hpp>
#include <entt/entt.hpp>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// #1824: a new base prefab and a node of the scene made into one: the file, the instance in its place under the same ids, what is
// refused, and that the world built from the level is the same before and after.

namespace {

namespace fs = std::filesystem;
namespace json = boost::json;
using prefab_node = scn::prefab_desc::prefab_node;

constexpr std::string_view k_inner = R"({"__type":"prefab_desc","__version":5,"children":[
	{"__id":"00000000000000f1","name":"gem","components":{"stat":{"__type":"stat_desc","hp":3}}}]})";

// Holder (a1) / Card (a2) with a child, a placed child and an instance with an override / Other (a5).
constexpr std::string_view k_world = R"({"__type":"world_desc","__version":5,"name":"w","systems":[],"children":[
	{"__id":"00000000000000a1","name":"Holder","transform":{"position":[10,0,0]},"children":[
		{"__id":"00000000000000a2","name":"Card","transform":{"position":[1,2,3],"rotation":[0,90,0],"scale":[2,2,2]},
		 "components":{"stat":{"__type":"stat_desc","hp":7}},"children":[
			{"__id":"00000000000000a3","name":"Face","transform":{"position":[0,1,0]}},
			{"__id":"00000000000000a4","name":"Socket","components":{"inner":{"__type":"prefab_desc","__parent":"res://prefabs/inner.prefab.desc"}},
			 "overrides":[{"target":["00000000000000f1"],"component":"stat","path":"/hp","value":99}]}]}]},
	{"__id":"00000000000000a5","name":"Other"}]})";

struct from_node_fixture : test_util::scene_env
{
	from_node_fixture()
	{
		fs::create_directories(content / "prefabs");
		rs->unregistrate_resolver(res::tag::default_protocol());
		rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ content },
			res::mount_access::read_write, res::write_policy::allow_all());
		write("prefabs/inner.prefab.desc", k_inner);
		services.base_descs = descs.get();
		services.base_resources = rs.get();
		services.base_assembler = assembler.get();
		scene.set_pusher([] { return true; });
		scene.set_world_reloader([](std::size_t) { return true; });
		edt::scene_command_sources sources{ documents, selection, services, {} };
		sources.create_prefab = [this](std::string_view folder, std::string_view name, const scn::prefab_desc& prefab, const cmd::call&) {
			++files_asked;
			return creator().create(services, folder, name, prefab);
		};
		registrations = edt::register_scene_commands(commands, std::move(sources));
		take_world(k_world);
	}

	~from_node_fixture() { rs->unregistrate_resolver(res::tag::default_protocol()); }

	edt::prefab_file_creator creator()
	{
		return edt::prefab_file_creator({ .descs = [this] { return descs.get(); }, .resources = [this] { return rs.get(); },
			.layers = [this] { return std::vector<fs::path>{ content }; }, .blocker = [this] { return blocker; } },
			[this](const res::tag&) { return claimed; });
	}

	void write(std::string_view name, std::string_view text) const
	{
		std::ofstream out(content / std::string(name), std::ios::binary);
		out << text;
	}

	std::string text_of(std::string_view name) const
	{
		std::ifstream in(content / std::string(name), std::ios::binary);
		return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
	}

	// The prefabs of the level come from the disk, on the resolver's thread: an open scene has them all.
	void wait_for_prefabs(const prefab_node& node)
	{
		for (const auto& [key, component] : node.components) {
			if (!component.parent_desc.is_valid()) continue;
			const auto loaded = rs->require_sync<desc::desc_base>(component.parent_desc.get_tag());
			BOOST_REQUIRE_MESSAGE(component.parent_desc.is_ready(), "not loaded: " << loaded.get_tag().view());
		}
		for (const prefab_node& child : node.children) wait_for_prefabs(child);
	}

	void take_world(std::string_view text)
	{
		world = load<scn::world_desc>(put("w.desc", text));
		BOOST_REQUIRE(world);
		wait_for_prefabs(world->get_root());
		scene.world_descs.assign(1, *world);
		scene.world_names.assign(1, "w");
		scene.world_tags.assign(1, world->get_tag());
		scene.active_world_idx = 0;
		scene.reset_history();
		scene.mark_clean();
	}

	cmd::result make(std::vector<std::string> ids, std::string_view name = "card", std::string_view folder = "prefabs",
		cmd::origin from = cmd::origin::agent("s1"))
	{
		json::array path;
		for (const std::string& id : ids) path.emplace_back(json::string("00000000000000" + id));
		return commands.invoke("prefab.create_from_node", json::object{ { "ref", json::object{ { "context", "w" }, { "path", path } } },
			{ "name", name }, { "folder", folder } }, from);
	}

	prefab_node& node(std::vector<std::uint64_t> path)
	{
		prefab_node* at = &scene.world_descs[0].get_root();
		for (const std::uint64_t id : path) {
			const auto child = std::ranges::find(at->children, id, &prefab_node::node_id);
			BOOST_REQUIRE((child != at->children.end()));
			at = &*child;
		}
		return *at;
	}

	std::string level_text() const { return json::serialize(scn::level_desc::build_json("lv", scene.world_descs, *descs)); }

	// The level as saved now, read back from its text and spawned.
	std::unique_ptr<scn::context_set> spawned(ecs::system_factory& systems)
	{
		const auto level = load<scn::level_desc>(put(std::format("lv{}.desc", ++levels), level_text()));
		BOOST_REQUIRE(level);
		auto set = std::make_unique<scn::context_set>("level", nullptr);
		set->set_base_services(systems, *assembler, *rs);
		set->load_from_desc(*level, systems, *assembler);
		pump();
		return set;
	}

	// Every node by its path; the root of the world is there too, with an empty one.
	static std::map<std::vector<std::uint64_t>, std::string> nodes_of(entt::registry& reg)
	{
		std::map<std::vector<std::uint64_t>, std::string> out;
		for (auto&& [entity, id] : reg.view<const scn::node_id_component>().each()) {
			std::string text = reg.get<scn::name_component>(entity).name;
			const glm::mat4 local = reg.get<scn::local_transform>(entity).local;
			for (glm::length_t column = 0; column < 4; ++column) {
				for (glm::length_t row = 0; row < 4; ++row) text += std::format(" {:.4f}", local[column][row] + 0.f);
			}
			if (const auto* stat = reg.try_get<test_util::stat_component>(entity)) text += std::format(" hp {}", stat->hp);
			if (const auto* rect = reg.try_get<scn::ui_rect>(entity)) {
				text += std::format(" rect {:.2f} {:.2f} {:.2f} {:.2f}", rect->min.x, rect->min.y, rect->max.x, rect->max.y);
			}
			out.emplace(id.path, std::move(text));
		}
		return out;
	}

	test_util::temp_dir dir{ "edt_prefab_from_node" };
	const fs::path content = dir.path() / "content";
	std::shared_ptr<scn::world_desc> world;
	edt::editor_services services;
	edt::scene_document scene;
	edt::editor_events events;
	edt::document_manager documents{ scene, events };
	test_util::prefab_preview_kinds prefab_kinds{ documents, services };
	edt::selection_service selection{ events };
	cmd::command_registry commands;
	std::vector<edt::registration> registrations;
	std::optional<std::string> blocker;
	std::string claimed;
	int files_asked = 0;
	int levels = 0;
};

}

BOOST_FIXTURE_TEST_SUITE(EdtPrefabFromNode, from_node_fixture)

BOOST_AUTO_TEST_CASE(TheNodeGoesIntoTheFile_AndAnInstanceTakesItsPlace)
{
	const cmd::result made = make({ "a1", "a2" });
	BOOST_REQUIRE_MESSAGE(made.ok, made.error);
	BOOST_TEST(made.value.at("tag").as_string() == "res://prefabs/card.prefab.desc");
	BOOST_TEST(std::string_view(made.value.at("message").as_string()).find("the file stays in the project") != std::string_view::npos);

	const prefab_node& instance = node({ 0xa1, 0xa2 });
	BOOST_TEST(instance.name == "Card");
	BOOST_TEST((instance.position == glm::vec3{ 1.f, 2.f, 3.f }));
	BOOST_TEST(instance.children.empty());
	BOOST_TEST(instance.overrides.empty());
	BOOST_TEST(instance.components.size() == 1u);
	const scn::prefab_desc* prefab = edt::override_edit::referenced_prefab(instance);
	BOOST_REQUIRE(prefab);
	BOOST_TEST(prefab->get_tag().view() == "res://prefabs/card.prefab.desc");

	const auto file = load<scn::prefab_desc>(res::tag{ "res://prefabs/card.prefab.desc" });
	BOOST_REQUIRE(file);
	BOOST_TEST(file->get_root().components.contains("stat"));
	BOOST_TEST((file->get_root().position == glm::vec3{ 0.f }));
	BOOST_REQUIRE_EQUAL(file->get_root().children.size(), 2u);
	BOOST_TEST(file->get_root().children[0].node_id == 0xa3u);
	BOOST_REQUIRE_EQUAL(file->get_root().children[1].overrides.size(), 1u);

	BOOST_TEST(scene.is_dirty());
	BOOST_REQUIRE(scene.history().next_undo());
	BOOST_TEST(scene.history().next_undo()->label.find("the file stays") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(TheWorldBuiltFromTheLevel_IsTheSame_NodeByNode)
{
	ecs::system_factory systems;
	const auto before = spawned(systems);
	const auto expected = nodes_of(before->get("w").state());
	BOOST_REQUIRE_EQUAL(expected.size(), 7u);
	BOOST_REQUIRE(expected.at({ 0xa1, 0xa2, 0xa4, 0xf1 }).ends_with("hp 99"));
	BOOST_REQUIRE(make({ "a1", "a2" }).ok);
	const auto after = spawned(systems);
	const auto actual = nodes_of(after->get("w").state());
	BOOST_REQUIRE_EQUAL(actual.size(), expected.size());
	for (const auto& [path, text] : expected) {
		BOOST_REQUIRE(actual.contains(path));
		BOOST_TEST(actual.at(path) == text);
	}
}

BOOST_AUTO_TEST_CASE(AnUndoBringsTheNodeBack_TheFileStays_AndARedoPutsTheInstanceBack)
{
	const std::string before = level_text();
	BOOST_REQUIRE(make({ "a1", "a2" }).ok);
	const std::string after = level_text();
	BOOST_TEST(after != before);
	BOOST_REQUIRE(scene.undo());
	BOOST_TEST(level_text() == before);
	BOOST_TEST(!scene.is_dirty());
	BOOST_TEST(fs::exists(content / "prefabs" / "card.prefab.desc"));
	BOOST_REQUIRE(scene.redo());
	BOOST_TEST(level_text() == after);
}

BOOST_AUTO_TEST_CASE(OverridesOnTheNodeItself_AreAppliedFromTheRootOfTheFile)
{
	take_world(R"({"__type":"world_desc","__version":5,"name":"w","systems":[],"children":[
		{"__id":"00000000000000a2","name":"Card","children":[
			{"__id":"00000000000000a3","name":"Face","components":{"stat":{"__type":"stat_desc","hp":3}}}],
		 "overrides":[{"target":["00000000000000a3"],"component":"stat","path":"/hp","value":42}]}]})");
	ecs::system_factory systems;
	const auto before = spawned(systems);
	const auto expected = nodes_of(before->get("w").state());
	BOOST_REQUIRE(expected.at({ 0xa2, 0xa3 }).ends_with("hp 42"));
	BOOST_REQUIRE(make({ "a2" }).ok);
	const auto after = spawned(systems);
	BOOST_TEST(nodes_of(after->get("w").state()).at({ 0xa2, 0xa3 }) == expected.at({ 0xa2, 0xa3 }));
}

BOOST_AUTO_TEST_CASE(ATimelineOutside_StillMovesAChildOfTheNode)
{
	const res::tag clip = put("move.anim.desc", R"({"__type":"timeline_desc","duration":1.0,"tracks":[
		{"target":["00000000000000a2","00000000000000a3"],"component":"transform","path":"/position","type":"vec3",
		 "times":[0.0,1.0],"values":[0,0,0,4,0,0]}]})");
	const auto held = require_loaded<scn::timeline_desc>(clip);
	scn::component_catalog catalog;
	scn::register_engine_components(catalog);
	std::uint64_t problems = 0;
	ecs::system_factory systems;
	const auto moved_to = [&] {
		const auto set = spawned(systems);
		entt::registry& reg = set->get("w").state();
		scn::attach_timeline_services(reg, { &catalog, rs.get(), descs.get(), &problems });
		const std::vector<std::uint64_t> holder{ 0xa1 };
		const std::vector<std::uint64_t> face{ 0xa1, 0xa2, 0xa3 };
		const entt::entity player = scn::node_index::get(reg).find(holder);
		const entt::entity target = scn::node_index::get(reg).find(face);
		BOOST_REQUIRE((player != entt::null && target != entt::null));
		BOOST_REQUIRE(scn::play_timeline(reg, player, clip));
		scn::timeline_frame frame;
		frame.dt = 0.25f;
		frame.unscaled_dt = 0.25f;
		scn::timeline_frame_output out;
		scn::update_timeline_players(reg, frame, out);
		BOOST_TEST(scn::timeline_player_problems(reg).empty());
		BOOST_REQUIRE(reg.all_of<scn::animated_trs>(target));
		return reg.get<scn::animated_trs>(target).position.x;
	};
	BOOST_TEST(moved_to() == 1.f);
	BOOST_REQUIRE(make({ "a1", "a2" }).ok);
	BOOST_TEST(moved_to() == 1.f);
}

BOOST_AUTO_TEST_CASE(ANodeOfAnInterface_KeepsItsLayout)
{
	take_world(R"({"__type":"world_desc","__version":5,"name":"w","systems":["scn::ui_layout"],"children":[
		{"__id":"00000000000000c1","name":"cam","components":{"camera":{"__type":"camera_desc","__version":2}}},
		{"__id":"00000000000000b1","name":"layout","components":{"root":{"__type":"ui_root_desc","size":[1000,500]}},"children":[
			{"__id":"00000000000000b2","name":"first","components":{"a":{"__type":"ui_anchor_desc","min":[0,0],"max":[0,0],"offset_min":[5,5],"offset_max":[25,25]}}},
			{"__id":"00000000000000b3","name":"card","components":{
				"a":{"__type":"ui_anchor_desc","min":[0.5,0],"max":[1,1],"offset_min":[10,20],"offset_max":[-10,-20]},
				"cap":{"__type":"ui_capture_desc"},"clip":{"__type":"ui_clip_desc"}},"children":[
				{"__id":"00000000000000b4","name":"title","components":{"a":{"__type":"ui_anchor_desc","min":[0,0],"max":[1,0],"offset_min":[4,4],"offset_max":[-4,44]}}}]},
			{"__id":"00000000000000b5","name":"last","components":{"a":{"__type":"ui_anchor_desc","min":[1,1],"max":[1,1],"offset_min":[-30,-30],"offset_max":[0,0]}}}]}]})");
	ecs::system_factory systems;
	scn::init_ui_layout_system(systems);
	const auto laid_out = [&] {
		const auto set = spawned(systems);
		for (int i = 0; i < 3; ++i) {
			set->update(std::chrono::duration<float>(0.016f));
			pump();
		}
		return nodes_of(set->get("w").state());
	};
	const auto expected = laid_out();
	BOOST_REQUIRE(expected.at({ 0xb1, 0xb3, 0xb4 }).find(" rect ") != std::string::npos);
	const cmd::result made = make({ "b1", "b3" });
	BOOST_REQUIRE_MESSAGE(made.ok, made.error);
	const auto actual = laid_out();
	BOOST_REQUIRE_EQUAL(actual.size(), expected.size());
	for (const auto& [path, text] : expected) {
		BOOST_REQUIRE(actual.contains(path));
		BOOST_TEST(actual.at(path) == text);
	}
	const std::vector<prefab_node>& siblings = node({ 0xb1 }).children;
	BOOST_REQUIRE_EQUAL(siblings.size(), 3u);
	BOOST_TEST(siblings[1].node_id == 0xb3u);
}

BOOST_AUTO_TEST_CASE(ANodeThatCannotBecomeAPrefab_IsRefusedWithTheReason_AndNoFileIsAskedFor)
{
	const std::string before = level_text();
	const auto refused = [&](std::vector<std::string> ids, std::string_view why) {
		const cmd::result made = make(std::move(ids));
		BOOST_TEST(!made.ok);
		BOOST_TEST(made.error.find(why) != std::string::npos, made.error);
	};
	refused({}, "the root of a world");
	refused({ "a1", "a2", "a4" }, "use Create Variant");
	refused({ "a1", "a2", "a4", "f1" }, "inside a prefab instance");
	refused({ "a9" }, "");
	BOOST_TEST(files_asked == 0);
	BOOST_TEST(level_text() == before);
	BOOST_TEST(!scene.is_dirty());
}

// An absolute path names the same node for every instance: the second marker would follow the unit of the first.
BOOST_AUTO_TEST_CASE(AnAnchorWithAPath_IsRefused_WhereverItLeads_AndAnEmptyOneIsNot)
{
	const auto with_target = [](std::string_view path, std::string_view context) {
		return std::format(R"({{"__type":"world_desc","__version":5,"name":"w","systems":[],"children":[
			{{"__id":"00000000000000a1","name":"Panel","children":[
				{{"__id":"00000000000000a2","name":"Marker","components":{{"follow":{{"__type":"screen_anchor_desc","target_context":"{}","target_path":{}}}}}}},
				{{"__id":"00000000000000a3","name":"Unit"}}]}},
			{{"__id":"00000000000000a5","name":"Other"}}]}})", context, path);
	};
	for (const auto& [path, context] : { std::pair{ "[165]", "" }, std::pair{ "[161,163]", "" }, std::pair{ "[161,163]", "arena" } }) {
		take_world(with_target(path, context));
		const cmd::result made = make({ "a1" });
		BOOST_TEST(!made.ok);
		BOOST_TEST(made.error.find("'follow' of 'Marker'") != std::string::npos, made.error);
		BOOST_TEST(made.error.find(std::format("target_path = {}", path)) != std::string::npos, made.error);
	}
	BOOST_TEST(files_asked == 0);
	take_world(with_target("[]", ""));
	const cmd::result made = make({ "a1" });
	BOOST_TEST(made.ok, made.error);
}

BOOST_AUTO_TEST_CASE(ACameraOfANamedWorld_IsRefused_OneOfTheEmbeddedWorldIsNot)
{
	const auto with_display = [](std::string_view world) {
		return std::format(R"({{"__type":"world_desc","__version":5,"name":"w","systems":[],"children":[
			{{"__id":"00000000000000a1","name":"Card","components":{{"show":{{"__type":"world_display_desc","world":"{}",
				"camera":["00000000000000c1"]}}}}}}]}})", world);
	};
	take_world(with_display("arena"));
	const cmd::result refused = make({ "a1" });
	BOOST_TEST(!refused.ok);
	BOOST_TEST(refused.error.find("'show' of 'Card'") != std::string::npos, refused.error);
	BOOST_TEST(refused.error.find("camera") != std::string::npos, refused.error);
	BOOST_TEST(refused.error.find("'arena'") != std::string::npos, refused.error);
	take_world(with_display(""));
	const cmd::result made = make({ "a1" });
	BOOST_TEST(made.ok, made.error);
}

BOOST_AUTO_TEST_CASE(ReferencesOfAModulesComponent_AreCheckedByItsSchema)
{
	const auto schema_of = [](std::string_view text) { return desc::parse_type_schema(json::parse(text).as_object()); };
	BOOST_REQUIRE(descs->register_schema(schema_of(R"({"name":"test.link","kind":"component","fields":[
		{"name":"to","kind":"node_ref","optional":true}]})")));
	BOOST_REQUIRE(descs->register_schema(schema_of(R"({"name":"test.aim","kind":"component","fields":[
		{"name":"targets","kind":"custom","default":[]}]})")));
	prefab_node card;
	card.name = "Card";
	card.node_id = 0xa1;
	card.children.emplace_back().node_id = 0xa2;
	const auto refusal = [&] { return edt::prefab_from_node::refusal(*assembler, card); };

	card.components["link"].type_name = "test.link";
	card.components["link"].overrides["to"] = "00000000000000a2";
	BOOST_TEST(refusal().empty(), refusal());
	card.components["link"].overrides["to"] = "00000000000000a5";
	BOOST_TEST(refusal().find("'link' of 'Card'") != std::string::npos, refusal());
	BOOST_TEST(refusal().find("to = 00000000000000a5") != std::string::npos, refusal());
	card.components.clear();

	card.components["aim"].type_name = "test.aim";
	card.components["aim"].overrides["targets"] = json::parse(R"([{"context":"","path":[]}])");
	BOOST_TEST(refusal().empty(), refusal());
	card.components["aim"].overrides["targets"] = json::parse(R"([{"context":"","path":[]},{"context":"","path":[161,162]}])");
	BOOST_TEST(refusal().find("'aim' of 'Card'") != std::string::npos, refusal());
	BOOST_TEST(refusal().find("targets[1].path = [161,162]") != std::string::npos, refusal());
}

// The records of a nested instance, a node a record adds and the content of the nested prefab are what the file would build.
BOOST_AUTO_TEST_CASE(AReferenceThatComesFromARecordOrANestedPrefab_IsRefusedToo)
{
	write("prefabs/marker.prefab.desc", R"({"__type":"prefab_desc","__version":5,"children":[
		{"__id":"00000000000000f1","name":"pin","components":{"follow":{"__type":"screen_anchor_desc"}}}]})");
	write("prefabs/aimed.prefab.desc", R"({"__type":"prefab_desc","__version":5,"children":[
		{"__id":"00000000000000f1","name":"pin","components":{"follow":{"__type":"screen_anchor_desc","target_path":[165]}}}]})");
	const auto with_instance = [](std::string_view prefab, std::string_view records) {
		return std::format(R"({{"__type":"world_desc","__version":5,"name":"w","systems":[],"children":[
			{{"__id":"00000000000000a1","name":"Card","children":[
				{{"__id":"00000000000000a2","name":"Slot","components":{{"p":{{"__type":"prefab_desc","__parent":"res://prefabs/{}.prefab.desc"}}}},
				 "overrides":[{}]}}]}}]}})", prefab, records);
	};
	const auto refused = [&](std::string_view prefab, std::string_view records, std::string_view node) {
		take_world(with_instance(prefab, records));
		const cmd::result made = make({ "a1" });
		BOOST_TEST(!made.ok);
		BOOST_TEST(made.error.find(std::format("'follow' of '{}'", node)) != std::string::npos, made.error);
	};
	refused("marker", R"({"target":["00000000000000f1"],"component":"follow","path":"/target_path","value":[165]})", "pin");
	refused("marker", R"({"target":[],"op":"add_node","value":{"__id":"00000000000000f2","name":"added",
		"components":{"follow":{"__type":"screen_anchor_desc","target_path":[165]}}}})", "added");
	refused("aimed", "", "pin");
	BOOST_TEST(files_asked == 0);
	take_world(with_instance("marker", ""));
	const cmd::result made = make({ "a1" });
	BOOST_TEST(made.ok, made.error);
}

BOOST_AUTO_TEST_CASE(ARecordAboveTheNode_ThatAnInstanceWouldLose_IsRefused_OneOfItsPlaceOrOfAChildIsNot)
{
	const auto with_record = [](std::string_view record) {
		return std::format(R"({{"__type":"world_desc","__version":5,"name":"w","systems":[],"children":[
			{{"__id":"00000000000000a1","name":"Holder","overrides":[{}],"children":[
				{{"__id":"00000000000000a2","name":"Card","components":{{"stat":{{"__type":"stat_desc","hp":7}}}},"children":[
					{{"__id":"00000000000000a3","name":"Face","components":{{"stat":{{"__type":"stat_desc","hp":3}}}}}}]}}]}}]}})", record);
	};
	for (const std::string_view record : {
			R"({"target":["00000000000000a2"],"component":"stat","path":"/hp","value":42})",
			R"({"target":["00000000000000a2"],"component":"stat","op":"remove"})",
			R"({"target":["00000000000000a2"],"op":"add_node","value":{"__id":"00000000000000a3","name":"Other"}})" }) {
		take_world(with_record(record));
		const cmd::result made = make({ "a1", "a2" });
		BOOST_TEST(!made.ok, record);
		BOOST_TEST(made.error.find("an override of 'Holder'") != std::string::npos, made.error);
		BOOST_TEST(made.error.find("on 'Card'") != std::string::npos, made.error);
	}
	BOOST_TEST(files_asked == 0);
	int number = 0;
	for (const std::string_view record : {
			R"({"target":["00000000000000a2"],"component":"transform","path":"/position","value":[4,5,6]})",
			R"({"target":["00000000000000a2","00000000000000a3"],"component":"stat","path":"/hp","value":42})" }) {
		take_world(with_record(record));
		ecs::system_factory systems;
		const auto before = spawned(systems);
		const auto expected = nodes_of(before->get("w").state());
		const cmd::result made = make({ "a1", "a2" }, std::format("kept{}", ++number));
		BOOST_REQUIRE_MESSAGE(made.ok, made.error);
		const auto after = spawned(systems);
		const auto actual = nodes_of(after->get("w").state());
		for (const auto& [path, text] : expected) {
			BOOST_REQUIRE(actual.contains(path));
			BOOST_TEST(actual.at(path) == text);
		}
	}
}

BOOST_AUTO_TEST_CASE(ANodeWhosePrefabsAreAsDeepAsTheLimit_IsRefused)
{
	write("prefabs/outer.prefab.desc", R"({"__type":"prefab_desc","__version":5,"children":[
		{"__id":"00000000000000e1","name":"in","components":{"p":{"__type":"prefab_desc","__parent":"res://prefabs/inner.prefab.desc"}}}]})");
	take_world(R"({"__type":"world_desc","__version":5,"name":"w","systems":[],"children":[
		{"__id":"00000000000000a1","name":"Card","children":[
			{"__id":"00000000000000a2","name":"Slot","components":{"p":{"__type":"prefab_desc","__parent":"res://prefabs/outer.prefab.desc"}}}]}]})");
	const std::string why = edt::prefab_from_node::refusal(*assembler, node({ 0xa1 }), 2);
	BOOST_TEST(why.find("nested deeper than 2") != std::string::npos, why);
	const std::string fits = edt::prefab_from_node::refusal(*assembler, node({ 0xa1 }), 3);
	BOOST_TEST(fits.empty(), fits);
}

BOOST_AUTO_TEST_CASE(ThePrefabPlacedTwice_BuildsTwoCardsOfTheirOwn)
{
	BOOST_REQUIRE(make({ "a1", "a2" }).ok);
	const cmd::result copied = commands.invoke("scene.node.duplicate", json::object{ { "ref", json::object{ { "context", "w" },
		{ "path", json::array{ "00000000000000a1", "00000000000000a2" } } } } }, cmd::origin::agent("s1"));
	BOOST_REQUIRE_MESSAGE(copied.ok, copied.error);
	BOOST_REQUIRE_EQUAL(node({ 0xa1 }).children.size(), 2u);
	const std::uint64_t second = node({ 0xa1 }).children[1].node_id;
	BOOST_REQUIRE(second != 0xa2u);
	ecs::system_factory systems;
	const auto set = spawned(systems);
	const auto nodes = nodes_of(set->get("w").state());
	BOOST_TEST(nodes.size() == 11u);
	for (const std::vector<std::uint64_t>& below : { std::vector<std::uint64_t>{ 0xa3 }, { 0xa4 }, { 0xa4, 0xf1 } }) {
		std::vector<std::uint64_t> in_first{ 0xa1, 0xa2 };
		std::vector<std::uint64_t> in_second{ 0xa1, second };
		in_first.insert(in_first.end(), below.begin(), below.end());
		in_second.insert(in_second.end(), below.begin(), below.end());
		BOOST_REQUIRE(nodes.contains(in_first) && nodes.contains(in_second));
		BOOST_TEST(nodes.at(in_first) == nodes.at(in_second));
	}
}

BOOST_AUTO_TEST_CASE(TheKeyOfTheReference_IsNoneTheNodeHad)
{
	BOOST_REQUIRE(make({ "a1", "a2" }, "stat").ok);
	const prefab_node& instance = node({ 0xa1, 0xa2 });
	BOOST_REQUIRE_EQUAL(instance.components.size(), 1u);
	BOOST_TEST(instance.components.begin()->first == "stat_2");
	BOOST_TEST(instance.components.begin()->second.type_name == "prefab_desc");
}

BOOST_AUTO_TEST_CASE(ARedoWhosePrefabIsGone_NamesTheFile)
{
	scene.set_file_exists([this](const res::tag& tag) { return rs->exists(tag); });
	BOOST_REQUIRE(make({ "a1", "a2" }).ok);
	BOOST_REQUIRE(scene.undo());
	BOOST_REQUIRE(scene.redo());
	BOOST_TEST(scene.missing_prefabs().empty());
	BOOST_REQUIRE(scene.undo());
	fs::remove(content / "prefabs" / "card.prefab.desc");
	BOOST_REQUIRE(scene.redo());
	BOOST_TEST(scene.missing_prefabs() == std::vector<std::string>{ "res://prefabs/card.prefab.desc" }, boost::test_tools::per_element());
}

BOOST_AUTO_TEST_CASE(AReferenceToAMemoryFile_IsRefused)
{
	put("stat.desc", R"({"__type":"stat_desc","hp":5})");
	take_world(R"({"__type":"world_desc","__version":5,"name":"w","systems":[],"children":[
		{"__id":"00000000000000a1","name":"Card","components":{"stat":"memory://t/stat.desc"}}]})");
	const cmd::result made = make({ "a1" });
	BOOST_TEST(!made.ok);
	BOOST_TEST(made.error.find("memory://t/stat.desc") != std::string::npos, made.error);
	BOOST_TEST(files_asked == 0);
}

BOOST_AUTO_TEST_CASE(AFileThatIsNotWritten_LeavesTheSceneAlone)
{
	const std::string before = level_text();
	write("prefabs/taken.prefab.desc", k_inner);
	const auto fails = [&](std::string_view name, std::string_view folder, const char* code) {
		const cmd::result made = make({ "a1", "a2" }, name, folder);
		BOOST_TEST(!made.ok);
		BOOST_TEST(made.code == code, made.error);
		BOOST_TEST(level_text() == before);
		BOOST_TEST(!scene.is_dirty());
	};
	fails("taken", "prefabs", "invalid_args");
	fails("card", "../outside", "invalid_args");
	fails(".prefab.desc", "prefabs", "invalid_args");
	blocker = "a migration runs";
	fails("card", "prefabs", "busy");
	blocker.reset();
	claimed = "the open level has that name";
	fails("card", "prefabs", "busy");
	BOOST_TEST(text_of("prefabs/taken.prefab.desc") == k_inner);
	BOOST_TEST(!fs::exists(content / "prefabs" / "card.prefab.desc"));
}

BOOST_AUTO_TEST_CASE(DuringPlay_NothingIsMade)
{
	scene.set_edits_locked(true);
	const cmd::result made = make({ "a1", "a2" });
	BOOST_TEST(!made.ok);
	BOOST_TEST(made.code == "busy");
	BOOST_TEST(files_asked == 0);
}

BOOST_AUTO_TEST_CASE(ABlankPrefab_LoadsWithOneNode_AndIsNeverWrittenOverAFile)
{
	const edt::document_creation made = creator().create(services, "prefabs", "new.prefab.desc", edt::prefab_file_creator::blank());
	BOOST_REQUIRE_MESSAGE(made.ok(), made.error);
	BOOST_TEST(made.tag.view() == "res://prefabs/new.prefab.desc");
	const auto file = load<scn::prefab_desc>(made.tag);
	BOOST_REQUIRE(file);
	BOOST_REQUIRE_EQUAL(file->get_root().children.size(), 1u);
	BOOST_TEST(file->get_root().children[0].node_id != 0u);

	const std::string text = text_of("prefabs/new.prefab.desc");
	BOOST_TEST(!creator().create(services, "prefabs", "new", edt::prefab_file_creator::blank()).ok());
	BOOST_TEST(text_of("prefabs/new.prefab.desc") == text);
}

BOOST_AUTO_TEST_CASE(TheWindowsForm_ShowsWhatIsWrong_AndKeepsAFailedSubmitOpen)
{
	edt::prefab_create_form form;
	std::string answer = "the disk is full";
	std::vector<std::string> asked;
	form.open("prefabs", "inner", [this](std::string_view folder, std::string_view name) { return creator().check(folder, name); },
		[&](const std::string& folder, const std::string& name) { asked.push_back(folder + "/" + name); return answer; });
	BOOST_TEST(!form.can_submit());
	BOOST_TEST(form.problem().find("already exists") != std::string::npos, form.problem());
	form.set_name("card");
	BOOST_TEST(form.can_submit());
	BOOST_TEST(!form.submit());
	BOOST_TEST(form.error() == "the disk is full");
	answer.clear();
	BOOST_TEST(form.submit());
	BOOST_TEST(asked == (std::vector<std::string>{ "prefabs/card", "prefabs/card" }), boost::test_tools::per_element());
	form.set_name("");
	BOOST_TEST(!form.can_submit());
}

BOOST_AUTO_TEST_SUITE_END()
