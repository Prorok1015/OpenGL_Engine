#include <boost/test/unit_test.hpp>
#include "test_manual_tasks.hpp"
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "edt_asset_database.h"
#include "edt_asset_browser_panel.h"
#include "edt_asset_search.h"
#include "edt_scene_document.h"
#include "edt_scene_search.h"
#include "settings/edt_editor_settings_panel.h"
#include <snk/desc/desc_schema.h>
#include <snk/desc/desc_system.h>
#include <snk/editor/edt_editor_events.h>
#include <snk/editor/edt_job_service.h>
#include <snk/editor/edt_search_index.h>
#include <snk/editor/edt_search_sources.h>
#include <filesystem>
#include <string>
#include <vector>

// The settings, field, asset and scene sources of the editor's search index (#1510).

BOOST_TEST_DONT_PRINT_LOG_VALUE(edt::search_kind)

namespace {

desc::field_schema field_of(std::string name, std::string key, desc::field_kind kind = desc::field_kind::f32)
{
	desc::field_schema field;
	field.name = std::move(name);
	field.key = std::move(key);
	field.kind = kind;
	return field;
}

}

BOOST_AUTO_TEST_SUITE(EdtSearchSourcesTests)

BOOST_AUTO_TEST_CASE(TheSettingsEntriesRevealWithTheirOwnLabel_SoTheWindowCanFrameTheField)
{
	std::vector<std::string> labels;
	for (const edt::settings_search_entry& entry : edt::editor_settings_search_entries([&labels](const std::string& label) { labels.push_back(label); return true; })) {
		BOOST_TEST_REQUIRE(static_cast<bool>(entry.reveal));
		BOOST_TEST(entry.reveal());
	}
	BOOST_TEST_REQUIRE(!labels.empty());
	BOOST_TEST(labels.front() == "Theme");
	BOOST_TEST(labels.back() == "Scale step");
}

BOOST_AUTO_TEST_CASE(TheSettingsSourceFindsTheFieldsAWindowRegistered_AndTheirKeywords)
{
	edt::search_index index;
	edt::settings_search_source settings(index);
	int revealed = 0;
	auto registration = settings.add(edt::editor_settings_search_entries([&revealed](const std::string&) { ++revealed; return true; }));

	const auto by_label = index.query("autosave unsaved");
	BOOST_TEST_REQUIRE(by_label.size() == 1u);
	BOOST_TEST(by_label[0].result.kind == edt::search_kind::setting);
	BOOST_TEST((by_label[0].result.path == std::vector<std::string>{ "Editor Settings", "Autosave" }));
	BOOST_TEST(by_label[0].source == "Settings");
	BOOST_TEST_REQUIRE(static_cast<bool>(by_label[0].result.reveal));
	BOOST_TEST(by_label[0].result.reveal());
	BOOST_TEST(revealed == 1);

	BOOST_TEST(!index.query("\xD0\xB0\xD0\xB2\xD1\x82\xD0\xBE\xD1\x81\xD0\xBE\xD1\x85\xD1\x80").empty());
	BOOST_TEST(!index.query("rotate step").empty());

	registration.reset();
	BOOST_TEST(index.query("autosave").empty());
}

BOOST_AUTO_TEST_CASE(TheFieldSourceListsTheFieldsOfTheSchemas_NotTheHiddenOnes_AndWalksIntoStructures)
{
	test_util::scene_env env;
	desc::type_schema shadow;
	shadow.name = "ZorbShadowParams";
	shadow.id = desc::schema_id(shadow.name);
	shadow.kind = desc::schema_kind::structure;
	shadow.fields = { field_of("Zbias", "zbias") };
	desc::type_schema light;
	light.name = "ZorbLight";
	light.id = desc::schema_id(light.name);
	light.kind = desc::schema_kind::component;
	desc::field_schema hidden = field_of("Zorb Internal Counter", "zorbcounter");
	hidden.editor_hidden = true;
	desc::field_schema intensity = field_of("Zorblax", "zorblax");
	intensity.tooltip = "zorbbrightness of the light";
	desc::field_schema shadow_field = field_of("ZorbShadow", "zorbshadow", desc::field_kind::structure);
	shadow_field.ref_type = "ZorbShadowParams";
	light.fields = { intensity, hidden, shadow_field };
	BOOST_REQUIRE(env.descs->schemas().add(shadow));
	BOOST_REQUIRE(env.descs->schemas().add(light));

	edt::search_index index;
	auto source = edt::add_schema_field_search_source(index, [&env] { return env.descs.get(); });

	const auto intensity_hits = index.query("zorblax");
	BOOST_TEST_REQUIRE(intensity_hits.size() == 1u);
	BOOST_TEST(intensity_hits[0].result.kind == edt::search_kind::field);
	BOOST_TEST((intensity_hits[0].result.path == std::vector<std::string>{ "Inspector", "ZorbLight" }));
	BOOST_TEST(!index.query("zorbbrightness").empty());
	BOOST_TEST(index.query("zorb internal counter").empty());

	const auto bias = index.query("zbias");
	BOOST_TEST_REQUIRE(bias.size() == 1u);
	BOOST_TEST((bias[0].result.path == std::vector<std::string>{ "Inspector", "ZorbLight", "ZorbShadow" }));

	BOOST_TEST(env.descs->schemas().remove("ZorbLight"));
	BOOST_TEST(index.query("zorblax").empty());
}

BOOST_AUTO_TEST_CASE(TheFieldSourceFollowsAFieldThatWasRenamed_WithTheSameNumberOfFields)
{
	test_util::scene_env env;
	desc::type_schema type;
	type.name = "ZorbRenamed";
	type.id = desc::schema_id(type.name);
	type.kind = desc::schema_kind::component;
	type.fields = { field_of("Zorbalpha", "zorbalpha") };
	BOOST_REQUIRE(env.descs->schemas().add(type));
	edt::search_index index;
	auto source = edt::add_schema_field_search_source(index, [&env] { return env.descs.get(); });
	BOOST_TEST(index.query("zorbalpha").size() == 1u);

	BOOST_REQUIRE(env.descs->schemas().remove("ZorbRenamed"));
	type.fields = { field_of("Zorbbeta", "zorbbeta") };
	BOOST_REQUIRE(env.descs->schemas().add(type));
	BOOST_TEST(index.query("zorbalpha").empty());
	BOOST_TEST(index.query("zorbbeta").size() == 1u);

	BOOST_REQUIRE(env.descs->schemas().remove("ZorbRenamed"));
	type.fields[0].editor_hidden = true;
	BOOST_REQUIRE(env.descs->schemas().add(type));
	BOOST_TEST(index.query("zorbbeta").empty());
}

BOOST_AUTO_TEST_CASE(TheSceneNodesOfTheShownWorld_AreListedParentsFirst_WithoutNodesThatHaveNoId)
{
	edt::scene_document state;
	state.world_names = { "main", "side" };
	state.world_descs.resize(2);
	scn::prefab_desc::prefab_node child;
	child.node_id = 2;
	child.name = "Child";
	scn::prefab_desc::prefab_node parent;
	parent.node_id = 1;
	parent.name = "Parent";
	parent.children.push_back(child);
	scn::prefab_desc::prefab_node nameless;
	nameless.name = "No id";
	state.world_descs[0].get_root().children = { parent, nameless };
	scn::prefab_desc::prefab_node other;
	other.node_id = 7;
	other.name = "Other";
	state.world_descs[1].get_root().children = { other };

	std::vector<std::string> seen;
	const auto collect = [&] {
		seen.clear();
		edt::visit_scene_nodes(state, [&](const edt::scene_search_node& node) {
			std::string line = node.world + ":" + node.name + ":";
			for (const std::uint64_t id : node.path) line += std::to_string(id) + "/";
			seen.push_back(line);
		});
	};
	collect();
	BOOST_TEST((seen == std::vector<std::string>{ "main:Parent:1/", "main:Child:1/2/" }));

	state.active_world_idx = 1;
	collect();
	BOOST_TEST((seen == std::vector<std::string>{ "side:Other:7/" }));

	state.active_world_idx = -1;
	collect();
	BOOST_TEST(seen.empty());
}

BOOST_AUTO_TEST_CASE(TheSceneSourceFindsTheNodesOfTheOpenScene_FollowsRenames_AndSaysWhyItIsOffInPlay)
{
	std::uint64_t generation = 1;
	std::string crate_name = "Crate";
	std::string off;
	std::vector<std::uint64_t> revealed;
	edt::scene_search_ports ports;
	ports.generation = [&] { return generation; };
	ports.visit = [&](const std::function<void(const edt::scene_search_node&)>& visit) {
		visit({ { 1 }, "Root Group", "main" });
		visit({ { 1, 2 }, crate_name, "main" });
	};
	ports.unavailable = [&] { return off; };
	ports.reveal = [&](const edt::scene_search_node& node) { revealed = node.path; return true; };
	edt::search_index index;
	auto source = edt::add_scene_search_source(index, std::move(ports));

	auto hits = index.query("crate");
	BOOST_TEST_REQUIRE(hits.size() == 1u);
	BOOST_TEST(hits[0].result.kind == edt::search_kind::object);
	BOOST_TEST((hits[0].result.path == std::vector<std::string>{ "Scene", "main" }));
	BOOST_TEST(hits[0].result.reveal());
	BOOST_TEST((revealed == std::vector<std::uint64_t>{ 1, 2 }));

	crate_name = "Barrel";
	BOOST_TEST(index.query("barrel").empty());
	generation = 2;
	BOOST_TEST(index.query("crate").empty());
	BOOST_TEST(index.query("barrel").size() == 1u);

	off = "scene search is off during Play";
	hits = index.query("barrel");
	BOOST_TEST_REQUIRE(hits.size() == 1u);
	BOOST_TEST(hits[0].result.kind == edt::search_kind::notice);
	BOOST_TEST(hits[0].result.title == "scene search is off during Play");
}

BOOST_AUTO_TEST_SUITE_END()

namespace {

struct asset_search_fixture
{
	asset_search_fixture() : lower("search_assets_lower"), upper("search_assets_upper") {}

	edt::asset_database& open()
	{
		db = std::make_unique<edt::asset_database>(jobs, &events, std::vector<std::filesystem::path>{ lower.path(), upper.path() });
		db->rebuild();
		test_util::pump(tasks);
		return *db;
	}

	test_util::temp_dir lower;
	test_util::temp_dir upper;
	ds::task_system tasks{ test_util::manual_tasks() };
	edt::editor_events events;
	edt::job_service jobs{ tasks, &events };
	std::unique_ptr<edt::asset_database> db;
};

}

BOOST_FIXTURE_TEST_SUITE(EdtAssetSearchSourceTests, asset_search_fixture)

BOOST_AUTO_TEST_CASE(TheAssetSourceFindsFilesByNameAndKind_AndFollowsAddedAndDeletedFiles)
{
	upper.write("textures/stone_wall.png", "png");
	upper.write("models/crate.glb", "glb");
	upper.write("readme.txt", "text");
	auto& database = open();
	edt::search_index index;
	res::tag revealed;
	auto source = edt::add_asset_search_source(index, database, [&revealed](const res::tag& tag) { revealed = tag; return true; });

	auto hits = index.query("stone");
	BOOST_TEST_REQUIRE(hits.size() == 1u);
	BOOST_TEST(hits[0].result.title == "stone_wall.png");
	BOOST_TEST(hits[0].result.kind == edt::search_kind::asset);
	BOOST_TEST(hits[0].result.reveal());
	BOOST_TEST(revealed.view() == hits[0].result.id);
	BOOST_TEST(index.query("model").size() == 1u);
	const auto root_file = index.query("readme");
	BOOST_TEST_REQUIRE(root_file.size() == 1u);
	BOOST_TEST((root_file[0].result.path == std::vector<std::string>{ "Assets" }));
	BOOST_TEST((hits[0].result.path == std::vector<std::string>{ "Assets", "textures" }));

	upper.write("textures/stone_floor.png", "png");
	res::file_change created;
	created.tag = res::tag::make("textures/stone_floor.png");
	created.kind = res::change_kind::created;
	created.self = true;
	database.apply_changes(std::vector<res::file_change>{ created });
	BOOST_TEST(index.query("stone").size() == 2u);

	std::filesystem::remove(upper.path() / "textures/stone_wall.png");
	res::file_change deleted;
	deleted.tag = res::tag::make("textures/stone_wall.png");
	deleted.kind = res::change_kind::deleted;
	database.apply_changes(std::vector<res::file_change>{ deleted });
	const auto left = index.query("stone");
	BOOST_TEST_REQUIRE(left.size() == 1u);
	BOOST_TEST(left[0].result.title == "stone_floor.png");
}

BOOST_AUTO_TEST_CASE(HashingAndUndoDoNotMoveThePathsRevision_ARenameAndAMoveDo)
{
	upper.write("textures/stone.png", "png");
	auto& database = open();
	edt::search_index index;
	auto source = edt::add_asset_search_source(index, database, {});
	BOOST_TEST(index.query("stone").size() == 1u);

	const std::uint64_t paths = database.paths_revision();
	upper.write("textures/stone.png", "png, written again");
	res::file_change modified;
	modified.tag = res::tag::make("textures/stone.png");
	modified.kind = res::change_kind::modified;
	modified.self = true;
	database.apply_changes(std::vector<res::file_change>{ modified });
	test_util::pump(tasks);
	BOOST_TEST(database.paths_revision() == paths);

	std::filesystem::rename(upper.path() / "textures/stone.png", upper.path() / "textures/rock.png");
	res::file_change gone;
	gone.tag = res::tag::make("textures/stone.png");
	gone.kind = res::change_kind::deleted;
	res::file_change came;
	came.tag = res::tag::make("textures/rock.png");
	came.kind = res::change_kind::created;
	database.apply_changes(std::vector<res::file_change>{ gone, came });
	BOOST_TEST(database.paths_revision() != paths);
	BOOST_TEST(index.query("stone").empty());
	BOOST_TEST(index.query("rock").size() == 1u);

	std::filesystem::create_directories(upper.path() / "moved");
	std::filesystem::rename(upper.path() / "textures/rock.png", upper.path() / "moved/rock.png");
	res::file_change from;
	from.tag = res::tag::make("textures/rock.png");
	from.kind = res::change_kind::deleted;
	res::file_change to;
	to.tag = res::tag::make("moved/rock.png");
	to.kind = res::change_kind::created;
	database.apply_changes(std::vector<res::file_change>{ from, to });
	const auto moved = index.query("rock");
	BOOST_TEST_REQUIRE(moved.size() == 1u);
	BOOST_TEST((moved[0].result.path == std::vector<std::string>{ "Assets", "moved" }));
}

BOOST_AUTO_TEST_CASE(TheBrowserShowsTheFolderAndPicksTheRowOfARevealedFile)
{
	edt::asset_browser_panel panel;
	BOOST_TEST(panel.reveal(res::tag::make("textures/stone.png")));
	BOOST_TEST(panel.current_folder() == std::filesystem::path{ "textures" });
	BOOST_TEST(panel.selection().contains("textures/stone.png"));
	BOOST_TEST(!panel.reveal(res::tag{}));
}

BOOST_AUTO_TEST_SUITE_END()
