#include <boost/test/unit_test.hpp>
#include "test_manual_tasks.hpp"
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "edt_asset_database.h"
#include "edt_asset_search.h"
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

using ids = std::vector<std::string>;

ids ids_of(const std::vector<edt::search_hit>& hits)
{
	ids out;
	for (const edt::search_hit& hit : hits) out.push_back(hit.result.id);
	return out;
}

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

BOOST_AUTO_TEST_CASE(TheSettingsSourceFindsTheFieldsAWindowRegistered_AndTheirKeywords)
{
	edt::search_index index;
	edt::settings_search_source settings(index);
	int revealed = 0;
	auto registration = settings.add(edt::editor_settings_search_entries([&revealed] { ++revealed; return true; }));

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
	shadow.kind = desc::schema_kind::structure;
	shadow.fields = { field_of("Zbias", "zbias") };
	desc::type_schema light;
	light.name = "ZorbLight";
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

BOOST_AUTO_TEST_SUITE_END()
