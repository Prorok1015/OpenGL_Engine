#include <boost/test/unit_test.hpp>
#include "test_instance_material_env.hpp"
#include "edt_document_creator.h"
#include "edt_instance_material_save.h"
#include "edt_nested_edit_commands.h"
#include <snk/command/cmd_registry.h>
#include <snk/editor/edt_document_manager.h>
#include <snk/editor/edt_editor_events.h>
#include <format>
#include <fstream>
#include <sstream>
#include <utility>
#include <vector>

// #1403 (EPIC-82 c, PR 4a): "Save to asset" and "Save as new" of the material an instance gives a node.

namespace {

struct save_fixture : instance_fixture
{
	edt::desc_file_layout files() const
	{
		edt::desc_file_layout layout;
		layout.top_layer = [] { return std::filesystem::absolute("./res"); };
		layout.layers = [] { return std::vector<std::filesystem::path>{ std::filesystem::absolute("./res") }; };
		layout.open_level_files = [] { return std::vector<std::string>{}; };
		return layout;
	}

	std::string material_file(std::string_view fields) const
	{
		return std::format(R"({{ "__type": "material_desc", "__version": {}{}{} }})", descs->current_version("material_desc"), fields.empty() ? "" : ", ", fields);
	}

	save_fixture()
	{
		std::ofstream(base_folder() / "a.mat.desc", std::ios::binary) << material_file("");
		rs->signal_changed(res::tag{ BASE_MATERIAL });
		pump();
	}

	edt::instance_material_save_ports ports()
	{
		return { edt::level_owner(scene), services, files(), open_asset, fail_step };
	}

	edt::document_creator names()
	{
		return edt::document_creator{ edt::document_creator::ports{
			[this] { return descs.get(); },
			[this] { return rs.get(); },
			[] { return std::vector<std::filesystem::path>{ std::filesystem::absolute("./res") }; },
			{},
			[] { return std::vector<std::pair<std::string, std::string>>{ { "material_desc", ".mat.desc" } }; },
			{} } };
	}

	static json::object read_file(std::string_view relative)
	{
		std::ifstream in(base_folder() / std::string(relative), std::ios::binary);
		std::stringstream text;
		text << in.rdbuf();
		return json::parse(text.str()).as_object();
	}

	std::string queue_of_file(std::string_view relative) const
	{
		const json::object file = read_file(relative);
		const json::value* queue = file.if_contains("queue");
		return queue && queue->is_string() ? std::string(queue->as_string()) : std::string{};
	}

	// A window whose value is the record "mix" (saved to the instance first), clean.
	std::unique_ptr<edt::data_document> window_with_record(std::string_view queue)
	{
		auto document = window(edt::instance_material_of(scene, services, site()));
		BOOST_REQUIRE(set_queue(*document, queue));
		BOOST_REQUIRE_MESSAGE(document->save().saved, "saving to the instance");
		return document;
	}

	const edt::instance_material_site site_value = site();
	std::function<const edt::document*(const res::tag&)> open_asset = {};
	std::function<std::string(std::string_view)> fail_step = {};
};

}

BOOST_FIXTURE_TEST_SUITE(EdtInstanceMaterialSave, save_fixture)

BOOST_AUTO_TEST_CASE(SaveToAsset_WritesTheFile_ThenTheRecordGoes_AndUndoBringsTheRecordBack)
{
	auto document = window_with_record("mix");
	BOOST_REQUIRE(records() == 1u);
	BOOST_TEST(queue_of_file("a.mat.desc").empty());
	const std::uint64_t generation = scene.generation();

	const std::optional<std::string> why = edt::save_to_asset(ports(), *document, site());

	BOOST_TEST(!why.has_value(), why.value_or(""));
	BOOST_TEST(queue_of_file("a.mat.desc") == "mix");
	BOOST_TEST(records() == 0u);
	BOOST_TEST(scene.generation() > generation);

	BOOST_REQUIRE(scene.undo());
	BOOST_REQUIRE(records() == 1u);
	BOOST_TEST(instance().overrides[0].value.as_object().at("queue").as_string() == "mix");
	BOOST_TEST(queue_of_file("a.mat.desc") == "mix");
}

BOOST_AUTO_TEST_CASE(SaveToAsset_OfAnUnsavedValue_WritesTheWindowsValue)
{
	auto document = window(edt::instance_material_of(scene, services, site()));
	BOOST_REQUIRE(set_queue(*document, "transparent"));
	BOOST_REQUIRE(document->is_dirty());

	const std::optional<std::string> why = edt::save_to_asset(ports(), *document, site());

	BOOST_TEST(!why.has_value(), why.value_or(""));
	BOOST_TEST(queue_of_file("a.mat.desc") == "transparent");
	BOOST_TEST(records() == 0u);
}

BOOST_AUTO_TEST_CASE(SaveToAsset_AFailureAfterTheFile_LosesNothing_AndARepeatTakesTheRecordOut)
{
	auto document = window_with_record("mix");
	fail_step = [](std::string_view step) { return step == "after_asset_file" ? std::string{ "injected" } : std::string{}; };

	const std::optional<std::string> failed = edt::save_to_asset(ports(), *document, site());

	BOOST_REQUIRE(failed.has_value());
	BOOST_TEST(*failed == "injected");
	BOOST_TEST(queue_of_file("a.mat.desc") == "mix");
	BOOST_REQUIRE(records() == 1u);
	BOOST_TEST(instance().overrides[0].value.as_object().at("queue").as_string() == "mix");

	fail_step = {};
	const std::optional<std::string> again = edt::save_to_asset(ports(), *document, site());

	BOOST_TEST(!again.has_value(), again.value_or(""));
	BOOST_TEST(queue_of_file("a.mat.desc") == "mix");
	BOOST_TEST(records() == 0u);
}

BOOST_AUTO_TEST_CASE(SaveToAsset_Refusals_WriteNothing)
{
	auto document = window_with_record("mix");
	const std::string before = queue_of_file("a.mat.desc");
	const std::uint64_t generation = scene.generation();

	scene.set_edits_locked(true);
	const std::optional<std::string> in_play = edt::save_to_asset(ports(), *document, site());
	BOOST_REQUIRE(in_play.has_value());
	BOOST_TEST(in_play->find("Play") != std::string::npos);
	scene.set_edits_locked(false);

	edt::override_edit::set_whole_value(instance(), std::span<const std::uint64_t>(&MESH_ID, 1), "mesh", "/material", json::value(canonical("other")),
		descs->current_version("mesh_node_desc"));
	const std::optional<std::string> stale = edt::save_to_asset(ports(), *document, site());
	BOOST_REQUIRE(stale.has_value());
	BOOST_TEST(stale->find("reload") != std::string::npos);

	BOOST_TEST(queue_of_file("a.mat.desc") == before);
	BOOST_TEST(scene.generation() == generation);
}

BOOST_AUTO_TEST_CASE(SaveToAsset_RefusesWhenTheFileIsOpenWithUnsavedEdits_AndForAFileOutsideTheTopLayer)
{
	auto document = window_with_record("mix");

	edt::data_document asset_window(services, files());
	BOOST_REQUIRE(asset_window.open(res::tag{ BASE_MATERIAL }).opened);
	BOOST_REQUIRE(set_queue(asset_window, "typed"));
	open_asset = [&asset_window](const res::tag&) -> const edt::document* { return &asset_window; };
	const std::optional<std::string> dirty = edt::save_to_asset(ports(), *document, site());
	BOOST_REQUIRE(dirty.has_value());
	BOOST_TEST(dirty->find("unsaved") != std::string::npos);
	open_asset = {};
	BOOST_TEST(queue_of_file("a.mat.desc").empty());

	edt::instance_material_save_ports lower = ports();
	lower.files.top_layer = [] { return std::filesystem::absolute("./res/another_top_layer"); };
	lower.files.layers = [] { return std::vector<std::filesystem::path>{ std::filesystem::absolute("./res"), std::filesystem::absolute("./res/another_top_layer") }; };
	const std::optional<std::string> below = edt::save_to_asset(lower, *document, site());
	BOOST_REQUIRE(below.has_value());
	BOOST_TEST(below->find("lower layer") != std::string::npos, *below);
	BOOST_TEST(queue_of_file("a.mat.desc").empty());
}

BOOST_AUTO_TEST_CASE(SaveAsNew_MakesTheFileWithTheOldBaseAsParent_AndTheRecordBecomesTheFile)
{
	auto document = window_with_record("mix");
	const edt::document_creator creator = names();
	res::tag created;
	const std::uint64_t generation = scene.generation();

	const std::optional<std::string> why = edt::save_as_new(ports(), creator, *document, &site_value, "instance_material_tests", "variant", created);

	BOOST_TEST(!why.has_value(), why.value_or(""));
	BOOST_TEST(created.view() == "res://instance_material_tests/variant.mat.desc");
	const json::object file = read_file("variant.mat.desc");
	BOOST_TEST(file.at("__parent").as_string() == BASE_MATERIAL);
	BOOST_TEST(file.at("queue").as_string() == "mix");
	BOOST_TEST(queue_of_file("a.mat.desc").empty());
	BOOST_REQUIRE(records() == 1u);
	BOOST_TEST(instance().overrides[0].value.as_string() == "res://instance_material_tests/variant.mat.desc");
	BOOST_TEST(scene.generation() > generation);

	BOOST_REQUIRE(scene.undo());
	BOOST_REQUIRE(records() == 1u);
	BOOST_TEST(instance().overrides[0].value.is_object());
}

BOOST_AUTO_TEST_CASE(SaveAsNew_RefusesATakenName_AndAnOrphanOnlyMakesTheFile)
{
	auto document = window_with_record("mix");
	const edt::document_creator creator = names();
	res::tag created;

	const std::optional<std::string> taken = edt::save_as_new(ports(), creator, *document, &site_value, "instance_material_tests", "a", created);
	BOOST_REQUIRE(taken.has_value());
	BOOST_TEST(queue_of_file("a.mat.desc").empty());
	BOOST_REQUIRE(records() == 1u);
	BOOST_TEST(instance().overrides[0].value.is_object());

	const std::optional<std::string> orphan = edt::save_as_new(ports(), creator, *document, nullptr, "instance_material_tests", "variant", created);
	BOOST_TEST(!orphan.has_value(), orphan.value_or(""));
	BOOST_TEST(read_file("variant.mat.desc").at("queue").as_string() == "mix");
	BOOST_REQUIRE(records() == 1u);
	BOOST_TEST(instance().overrides[0].value.is_object());
}

BOOST_AUTO_TEST_CASE(SaveToAsset_KeepsWhatTheFileGotMeanwhile_OnlyTheWindowsOwnValuesGoIn)
{
	auto document = window_with_record("mix");
	std::ofstream(base_folder() / "a.mat.desc", std::ios::binary) << material_file(R"("defines": ["FROM_DISK"])");

	const std::optional<std::string> why = edt::save_to_asset(ports(), *document, site());

	BOOST_TEST(!why.has_value(), why.value_or(""));
	const json::object file = read_file("a.mat.desc");
	BOOST_TEST(file.at("queue").as_string() == "mix");
	BOOST_REQUIRE(file.if_contains("defines"));
	BOOST_TEST(file.at("defines").as_array().at(0).as_string() == "FROM_DISK");
}

BOOST_AUTO_TEST_CASE(SaveToAsset_OfAFileWithItsOwnParent_KeepsItsHeader)
{
	std::ofstream(base_folder() / "c.mat.desc", std::ios::binary) << material_file(R"("defines": ["C"])");
	std::ofstream(base_folder() / "a.mat.desc", std::ios::binary)
		<< material_file(R"("__guid": "7c3e9a51-2b84-4d0f-9e6a-1f5b8d2c4a90", "__parent": "res://instance_material_tests/c.mat.desc")");
	auto document = window(edt::instance_material_of(scene, services, site()));
	BOOST_REQUIRE(set_queue(*document, "mix"));
	BOOST_REQUIRE(document->save().saved);

	const std::optional<std::string> why = edt::save_to_asset(ports(), *document, site());

	BOOST_TEST(!why.has_value(), why.value_or(""));
	const json::object file = read_file("a.mat.desc");
	BOOST_TEST(file.at("queue").as_string() == "mix");
	BOOST_TEST(file.at("__parent").as_string() == "res://instance_material_tests/c.mat.desc");
	BOOST_TEST(file.at("__guid").as_string() == "7c3e9a51-2b84-4d0f-9e6a-1f5b8d2c4a90");
}

BOOST_AUTO_TEST_CASE(SaveToAsset_WhenTheNodeIsGone_RefusesBeforeWritingTheFile)
{
	auto document = window_with_record("mix");
	scene.world_descs[0].get_root().children.clear();

	const std::optional<std::string> why = edt::save_to_asset(ports(), *document, site());

	BOOST_REQUIRE(why.has_value());
	BOOST_TEST(why->find("reload") != std::string::npos);
	BOOST_TEST(queue_of_file("a.mat.desc").empty());
}

BOOST_AUTO_TEST_CASE(SaveAsNew_OfALowerLayerBase_IsNoObstacle_AndAFailureAfterTheFileLeavesTheRecord)
{
	auto document = window_with_record("mix");
	edt::instance_material_save_ports lower = ports();
	lower.files.top_layer = [] { return std::filesystem::absolute("./res/another_top_layer"); };
	BOOST_TEST(!edt::save_as_new_blocker(lower, names(), *document, &site_value).has_value());

	fail_step = [](std::string_view step) { return step == "after_new_file" ? std::string{ "injected" } : std::string{}; };
	res::tag created;
	const std::optional<std::string> failed = edt::save_as_new(ports(), names(), *document, &site_value, "instance_material_tests", "variant", created);

	BOOST_REQUIRE(failed.has_value());
	BOOST_TEST(*failed == "injected");
	BOOST_TEST(read_file("variant.mat.desc").at("queue").as_string() == "mix");
	BOOST_REQUIRE(records() == 1u);
	BOOST_TEST(instance().overrides[0].value.is_object());
}

BOOST_AUTO_TEST_CASE(SaveToAsset_WhenThePrefabGivesAnotherMaterial_TheRecordBecomesTheTagOfTheFile)
{
	std::ofstream(base_folder() / "b.mat.desc", std::ios::binary) << material_file("");
	json::object other = canonical("mix");
	other["__parent"] = "res://instance_material_tests/b.mat.desc";
	edt::override_edit::set_whole_value(instance(), std::span<const std::uint64_t>(&MESH_ID, 1), "mesh", "/material", json::value(other),
		descs->current_version("mesh_node_desc"));
	auto document = window(edt::instance_material_of(scene, services, site()));

	const std::optional<std::string> why = edt::save_to_asset(ports(), *document, site());

	BOOST_TEST(!why.has_value(), why.value_or(""));
	BOOST_TEST(queue_of_file("b.mat.desc") == "mix");
	BOOST_TEST(queue_of_file("a.mat.desc").empty());
	BOOST_REQUIRE(records() == 1u);
	BOOST_TEST(instance().overrides[0].value.as_string() == "res://instance_material_tests/b.mat.desc");
}

BOOST_AUTO_TEST_CASE(SaveToAsset_OfABrokenParent_RefusesAndTouchesNothing)
{
	json::object broken = canonical("mix");
	broken["__parent"] = "res://instance_material_tests/missing.mat.desc";
	edt::override_edit::set_whole_value(instance(), std::span<const std::uint64_t>(&MESH_ID, 1), "mesh", "/material", json::value(broken),
		descs->current_version("mesh_node_desc"));
	auto document = window(edt::instance_material_of(scene, services, site()));
	const std::string before = queue_of_file("a.mat.desc");
	const std::uint64_t generation = scene.generation();

	const std::optional<std::string> why = edt::save_to_asset(ports(), *document, site());

	BOOST_REQUIRE(why.has_value());
	BOOST_TEST(queue_of_file("a.mat.desc") == before);
	BOOST_TEST(!std::filesystem::exists(base_folder() / "missing.mat.desc"));
	BOOST_TEST(scene.generation() == generation);
	BOOST_REQUIRE(records() == 1u);
	BOOST_TEST(instance().overrides[0].value.is_object());
}

BOOST_AUTO_TEST_CASE(SaveToAsset_WhenTheProjectMayNotBeWritten_LeavesTheFileTheNodeAndTheWindowAsTheyWere)
{
	auto document = window_with_record("mix");
	BOOST_REQUIRE(set_queue(*document, "transparent"));
	BOOST_REQUIRE(document->is_dirty());
	edt::instance_material_save_ports locked = ports();
	locked.files.write_blocker = [] { return std::optional<std::string>{ "a migration is running" }; };
	const std::uint64_t generation = scene.generation();

	const std::optional<std::string> why = edt::save_to_asset(locked, *document, site());

	BOOST_REQUIRE(why.has_value());
	BOOST_TEST(why->find("migration") != std::string::npos);
	BOOST_TEST(queue_of_file("a.mat.desc").empty());
	BOOST_TEST(scene.generation() == generation);
	BOOST_REQUIRE(records() == 1u);
	BOOST_TEST(instance().overrides[0].value.as_object().at("queue").as_string() == "mix");
	BOOST_TEST(document->is_dirty());
	BOOST_TEST(document->shown().at("queue").as_string() == "transparent");
}

BOOST_AUTO_TEST_CASE(SaveToAsset_OfAFileInAnOlderFormat_SaysToOpenAndSaveItFirst_AndWritesNothing)
{
	auto document = window_with_record("mix");
	std::ofstream(base_folder() / "a.mat.desc", std::ios::binary) << R"({ "__type": "material_desc" })";
	const std::uint64_t generation = scene.generation();

	const std::optional<std::string> why = edt::save_to_asset(ports(), *document, site());

	BOOST_REQUIRE(why.has_value());
	BOOST_TEST(why->find("open and save the material first") != std::string::npos, *why);
	BOOST_TEST(queue_of_file("a.mat.desc").empty());
	BOOST_TEST(scene.generation() == generation);
	BOOST_REQUIRE(records() == 1u);
}

BOOST_AUTO_TEST_CASE(TheAssetOfTheValue_IsItsParentFile_AndABlockerNamesPlay)
{
	auto document = window(edt::instance_material_of(scene, services, site()));

	const std::optional<res::tag> asset = edt::instance_asset_of(*document);

	BOOST_REQUIRE(asset.has_value());
	BOOST_TEST(asset->view() == BASE_MATERIAL);
	BOOST_TEST(!edt::save_to_asset_blocker(ports(), *document).has_value());

	scene.set_edits_locked(true);
	BOOST_TEST(edt::save_to_asset_blocker(ports(), *document).has_value());
	BOOST_TEST(edt::save_as_new_blocker(ports(), names(), *document, &site_value).has_value());
}

BOOST_AUTO_TEST_SUITE_END()

namespace {

// editor.save_to_asset and editor.save_as_new of the agent on the real saves: the ports are the editor's own functions over the real files.
struct agent_nested_fixture : save_fixture
{
	agent_nested_fixture()
	{
		auto document = window_with_record("mix");
		link = documents.open_instance(std::move(document), scene.id(), edt::instance_material_anchor(site()));
		edt::nested_edit_ports wired{ .documents = documents };
		wired.save_to_asset_blocker = [this](edt::document_id id) {
			const edt::data_document* window = data(id);
			return window ? edt::save_to_asset_blocker(ports(), *window) : std::optional<std::string>("no such link");
		};
		wired.save_as_new_blocker = [this](edt::document_id id) {
			const edt::data_document* window = data(id);
			return window ? edt::save_as_new_blocker(ports(), creator, *window, &site_value) : std::optional<std::string>("no such link");
		};
		wired.save_to_asset = [this](edt::document_id id) -> edt::save_outcome {
			edt::save_progress progress;
			std::optional<std::string> why = edt::save_to_asset(ports(), *data(id), site_value, &progress);
			return { why.value_or(std::string{}), progress.file_written, progress.node_changed };
		};
		wired.save_as_new = [this](edt::document_id id, const std::string& folder, const std::string& name, res::tag& created) -> edt::save_outcome {
			edt::save_progress progress;
			std::optional<std::string> why = edt::save_as_new(ports(), creator, *data(id), &site_value, folder, name, created, &progress);
			return { why.value_or(std::string{}), progress.file_written, progress.node_changed };
		};
		wired.new_name_problem = [this](const std::string& folder, const std::string& name) { return creator.check(folder, "material_desc", name); };
		wired.new_file_of = [this](const std::string& folder, const std::string& name) {
			return (folder.empty() ? std::string{} : folder + "/") + creator.file_name_of("material_desc", name);
		};
		wired.instance_fields = [](edt::document_id) { return std::vector<std::string>{ "queue" }; };
		wired.instance_asset = [this](edt::document_id id) { return edt::instance_asset_of(*data(id)); };
		edt::register_nested_edit_commands(commands, std::move(wired), registrations);
	}

	edt::data_document* data(edt::document_id id) { return dynamic_cast<edt::data_document*>(documents.find(id)); }

	cmd::result call(std::string_view id, std::string args, const cmd::origin& from = cmd::origin::ui())
	{
		return commands.invoke(id, json::parse(args), from);
	}

	std::string link_args() const { return R"({"document":)" + std::to_string(link) + "}"; }

	std::string new_args(std::string_view folder, std::string_view name) const
	{
		return R"({"document":)" + std::to_string(link) + R"(,"folder":")" + std::string(folder) + R"(","name":")" + std::string(name) + R"("})";
	}

	edt::editor_events events;
	edt::document_manager documents{ scene, events };
	edt::document_creator creator{ names() };
	cmd::command_registry commands;
	std::vector<edt::registration> registrations;
	edt::document_id link = 0;
};

}

BOOST_FIXTURE_TEST_SUITE(EdtInstanceMaterialAgentSaves, agent_nested_fixture)

BOOST_AUTO_TEST_CASE(SaveToAsset_WritesTheRealFile_AndTheRecordGoes)
{
	const cmd::result saved = call("editor.save_to_asset", link_args());
	BOOST_REQUIRE_MESSAGE(saved.ok, saved.error);
	BOOST_TEST(queue_of_file("a.mat.desc") == "mix");
	BOOST_TEST(records() == 0u);
}

BOOST_AUTO_TEST_CASE(SaveAsNew_MakesTheRealFile_AndTheRecordPointsAtIt)
{
	const cmd::result saved = call("editor.save_as_new", new_args("instance_material_tests", "face2"));
	BOOST_REQUIRE_MESSAGE(saved.ok, saved.error);
	BOOST_TEST(saved.value.at("created").as_string() == "res://instance_material_tests/face2.mat.desc");
	BOOST_TEST(queue_of_file("face2.mat.desc") == "mix");
	BOOST_REQUIRE(records() == 1u);
	BOOST_TEST(instance().overrides[0].value.is_string());
}

BOOST_AUTO_TEST_CASE(SaveAsNew_RefusesAPlaceOutsideRes_AnAbsolutePath_AndAFileThatIsThere)
{
	for (const char* folder : { "..", "../outside", "/abs", "C:/x" }) {
		BOOST_TEST(call("editor.save_as_new", new_args(folder, "x")).code == cmd::codes::invalid_args, folder);
	}
	BOOST_TEST(call("editor.save_as_new", new_args("instance_material_tests", "a")).code == cmd::codes::invalid_args);
	BOOST_TEST(!std::filesystem::exists(base_folder().parent_path().parent_path() / "x.mat.desc"));
	BOOST_TEST(queue_of_file("a.mat.desc").empty());
}

BOOST_AUTO_TEST_CASE(ARecordThatChangedInTheLevel_StopsBothSaves_WithTheBlockersReason)
{
	edt::override_edit::set_whole_value(instance(), std::span<const std::uint64_t>(&MESH_ID, 1), "mesh", "/material",
		json::value(canonical("transparent")), descs->current_version("mesh_node_desc"));
	BOOST_TEST(call("editor.save_to_asset", link_args()).code == "disabled");
	BOOST_TEST(call("editor.save_as_new", new_args("instance_material_tests", "face3")).code == "disabled");
	BOOST_TEST(queue_of_file("a.mat.desc").empty());
}

BOOST_AUTO_TEST_CASE(TheValuesChangedAfterTheQuestion_AreNotWrittenByTheAnswer)
{
	const cmd::command_desc* to_asset = commands.find("editor.save_to_asset");
	BOOST_REQUIRE(to_asset && to_asset->describe);
	cmd::call asked;
	asked.args = json::parse(link_args());
	asked.from = cmd::origin::agent("s1");
	asked.confirmation = "t1";
	BOOST_REQUIRE(to_asset->describe(asked).has_value());
	BOOST_REQUIRE(set_queue(*data(link), "transparent"));
	const cmd::result refused = to_asset->invoke(asked);
	BOOST_TEST(refused.code == cmd::codes::stale);
	BOOST_TEST(queue_of_file("a.mat.desc").empty());
}

BOOST_AUTO_TEST_CASE(AFailureAfterTheSharedFileWasWritten_IsPartial_AndNamesTheFile)
{
	fail_step = [](std::string_view step) { return step == "after_asset_file" ? std::string("simulated") : std::string{}; };
	const cmd::result partial = call("editor.save_to_asset", link_args());
	BOOST_TEST(partial.code == cmd::codes::failed);
	BOOST_REQUIRE(partial.value.is_object());
	BOOST_TEST(partial.value.at("partial").as_bool());
	BOOST_TEST(!partial.value.at("saved").as_bool());
	BOOST_TEST(partial.value.at("asset").as_string() == BASE_MATERIAL);
	BOOST_TEST(queue_of_file("a.mat.desc") == "mix");
	BOOST_TEST(records() == 1u);
}

BOOST_AUTO_TEST_CASE(AFailureAfterTheNewFile_IsPartial_AndNamesTheFile)
{
	fail_step = [](std::string_view step) { return step == "after_new_file" ? std::string("simulated") : std::string{}; };
	const cmd::result partial = call("editor.save_as_new", new_args("instance_material_tests", "face4"));
	BOOST_TEST(partial.code == cmd::codes::failed);
	BOOST_REQUIRE(partial.value.is_object());
	BOOST_TEST(partial.value.at("partial").as_bool());
	BOOST_TEST(partial.value.at("created").as_string() == "res://instance_material_tests/face4.mat.desc");
	BOOST_TEST(queue_of_file("face4.mat.desc") == "mix");
}

BOOST_AUTO_TEST_SUITE_END()
