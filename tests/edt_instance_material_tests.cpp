#include <boost/test/unit_test.hpp>
#include "test_instance_material_env.hpp"
#include "edt_material_preview_content.h"
#include "edt_material_window_model.h"
#include "edt_nested_edit_commands.h"
#include <snk/command/cmd_registry.h>
#include <snk/editor/edt_document_manager.h>
#include <snk/editor/edt_editor_events.h>
#include "edt_save_all.h"
#include <snk/model_codec/res_asset_id.h>
#include <snk/model_codec/res_reference.h>
#include <snk/resource/res_asset_index.h>
#include <iterator>

namespace {

// The guid of one file, as the project's asset index gives it.
struct one_asset_index final : res::asset_index
{
	res::asset_id id;
	res::tag path;

	std::optional<res::asset_id> id_of(const res::tag& tag) const override
	{
		return tag == path ? std::optional{ id } : std::nullopt;
	}
	std::optional<res::tag> path_of(const res::asset_id& of) const override
	{
		return of == id ? std::optional{ path } : std::nullopt;
	}
};

std::string read_file(const std::filesystem::path& path)
{
	std::ifstream in(path, std::ios::binary);
	return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}

}

BOOST_FIXTURE_TEST_SUITE(EdtInstanceMaterial, instance_fixture)

BOOST_AUTO_TEST_CASE(TheAnchor_NamesTheWorldTheInstanceTheMeshNodeAndTheField)
{
	BOOST_TEST(edt::instance_material_anchor(site()) == "world:w0/node:c5/e1/mesh/material");
	BOOST_TEST(edt::instance_material_anchor({ "w0", { 0xc5, 0xab }, {}, "mesh" }) == "world:w0/node:c5.ab/mesh/material");
}

BOOST_AUTO_TEST_CASE(TwoSitesNeverShareAnAnchor_ASlashInANameIsWrittenOut)
{
	BOOST_TEST(edt::instance_material_anchor({ "w0", { 0xa }, {}, "b/material" }) != edt::instance_material_anchor({ "w0", { 0xa }, { 0xb }, "material" }));
	BOOST_TEST(edt::instance_material_anchor({ "a/b", { 1 }, {}, "m" }) != edt::instance_material_anchor({ "a", { 1 }, {}, "b/m" }));
	BOOST_TEST(edt::instance_material_anchor({ "a/b", { 1 }, {}, "m" }) == "world:a%2Fb/node:1/m/material");
	BOOST_TEST(edt::instance_material_anchor({ "100%", { 1 }, {}, "m" }) == "world:100%25/node:1/m/material");
}

BOOST_AUTO_TEST_CASE(TheAnchorParser_IsTheInverseOfTheAnchor)
{
	const std::vector<edt::instance_material_site> sites{ site(), { "w0", { 0xc5, 0xab }, {}, "mesh" }, { "a/b", { 1 }, { 0xf, 0x10 }, "m/n" }, { "100%", { 1 }, {}, "m" } };
	for (const edt::instance_material_site& each : sites) {
		const auto parsed = edt::parse_instance_material_anchor(edt::instance_material_anchor(each));
		BOOST_REQUIRE(parsed.has_value());
		BOOST_TEST(parsed->world == each.world);
		BOOST_TEST(parsed->instance == each.instance);
		BOOST_TEST(parsed->target == each.target);
		BOOST_TEST(parsed->component == each.component);
	}
}

BOOST_AUTO_TEST_CASE(TheAnchorParser_RefusesTextThatIsNoAnchor)
{
	for (const char* text : { "", "node:1", "world:w0/node:1/mesh", "world:w0/node:1/mesh/albedo", "world:w0/node:/mesh/material", "world:w0/node:zz/mesh/material",
			"world:w0/node:1.//mesh/material", "world:w0/node:1/q/mesh/material", "world:w0/node:1/1/2/mesh/material", "world:w%/node:1/mesh/material",
			"world:w0/node:1//material", "world:w0/node:1/xyz/mesh/material" }) {
		BOOST_TEST(!edt::parse_instance_material_anchor(text).has_value(), text);
	}
}

BOOST_AUTO_TEST_CASE(TheAnchorParser_RefusesAnAnchorThatIsNotWrittenAsTheWriterWritesIt)
{
	for (const char* text : { "world:w0/node:C5/mesh/material", "world:w0/node:0c5/mesh/material", "world:/node:c5/mesh/material", "world:w0/node:c5.01/mesh/material" }) {
		BOOST_TEST(!edt::parse_instance_material_anchor(text).has_value(), text);
	}
	BOOST_TEST(edt::parse_instance_material_anchor("world:w0/node:c5/mesh/material").has_value());
}

BOOST_AUTO_TEST_CASE(ASourceWithAScheme_IsTheSameTagAsOneBelowRes)
{
	BOOST_TEST((edt::tag_of_text("res://materials/face.mat.desc") == edt::tag_of_text("materials/face.mat.desc")));
	BOOST_TEST(edt::tag_of_text("engine://m.mat.desc").protocol() == "engine");
}

BOOST_AUTO_TEST_CASE(TheParentOfTheOpenedValue_MustBeTheSource_AnEmbeddedMaterialTakesAny)
{
	edt::instance_material_value opened = edt::instance_material_of(scene, services, site());
	BOOST_REQUIRE(opened.error.empty());
	const std::string parent(opened.value.value.at("__parent").as_string());
	BOOST_TEST(!edt::instance_parent_mismatch(opened.value.value, edt::tag_of_text(parent)).has_value());
	const std::string relative = parent.starts_with("res://") ? parent.substr(6) : parent;
	BOOST_TEST(!edt::instance_parent_mismatch(opened.value.value, edt::tag_of_text("res://" + relative)).has_value());
	const auto other = edt::instance_parent_mismatch(opened.value.value, edt::tag_of_text("materials/other.mat.desc"));
	BOOST_REQUIRE(other.has_value());
	BOOST_TEST(other->find("not the `source` given") != std::string::npos);

	json::object embedded = opened.value.value;
	embedded.erase("__parent");
	BOOST_TEST(!edt::instance_parent_mismatch(embedded, edt::tag_of_text("materials/other.mat.desc")).has_value());
	embedded["__parent"] = "";
	BOOST_TEST(!edt::instance_parent_mismatch(embedded, edt::tag_of_text("materials/other.mat.desc")).has_value());
}

BOOST_AUTO_TEST_CASE(AParentThatIsNoString_IsAMismatch)
{
	for (const json::value& parent : { json::value(5), json::value(nullptr), json::value(json::object{}) }) {
		BOOST_TEST(edt::instance_parent_mismatch(json::object{ { "__parent", parent } }, edt::tag_of_text("a.mat.desc")).has_value());
	}
}

BOOST_AUTO_TEST_CASE(AnInstanceWithoutARecord_OpensAValueOverThePrefabsMaterial)
{
	const edt::instance_material_value opened = edt::instance_material_of(scene, services, site());

	BOOST_REQUIRE_MESSAGE(opened.error.empty(), opened.error);
	BOOST_TEST(opened.value.value.at("__type").as_string() == "material_desc");
	BOOST_TEST(opened.value.value.at("__parent").as_string() == BASE_MATERIAL);
	BOOST_TEST(opened.value.label == "Material of Inst");
	BOOST_TEST(records() == 0u);
}

// #2021: the mesh is on the root of a model that stands inside the prefab, with and without a record of the level on it.
BOOST_AUTO_TEST_CASE(TheMaterialOfTheRootOfANestedInstance_OpensWithAndWithoutARecord)
{
	put("part.prefab.desc", R"({ "__type": "prefab_desc", "__version": 5, "components": {
		"mesh": { "__type": "mesh_node_desc", "vx_end": 3, "ind_end": 3, "material": "res://instance_material_tests/a.mat.desc" } } })");
	put("holder.prefab.desc", R"({ "__type": "prefab_desc", "__version": 5, "children": [ { "__id": "00000000000000e1", "name": "part",
		"components": { "inst": { "__type": "prefab_desc", "__parent": "memory://t/part.prefab.desc" } } } ] })");
	instance().components["inst"].parent_desc = require_loaded<desc::desc_base>(tag_of("holder.prefab.desc"));

	const edt::instance_material_value of_prefab = edt::instance_material_of(scene, services, site());
	BOOST_REQUIRE_MESSAGE(of_prefab.error.empty(), of_prefab.error);
	BOOST_TEST(of_prefab.value.value.at("__parent").as_string() == BASE_MATERIAL);

	edt::override_edit::set_whole_value(instance(), std::span<const std::uint64_t>(&MESH_ID, 1), "mesh", "/material", json::value(canonical("transparent")),
		descs->current_version("mesh_node_desc"));
	const edt::instance_material_value of_record = edt::instance_material_of(scene, services, site());
	BOOST_REQUIRE_MESSAGE(of_record.error.empty(), of_record.error);
	BOOST_TEST(of_record.value.value.at("queue").as_string() == "transparent");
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

BOOST_AUTO_TEST_CASE(TheSink_WritesIntoTheWorldTheWindowWasOpenedFor_NotTheActiveOne)
{
	scene.world_descs.push_back(scene.world_descs[0]);
	scene.world_names.emplace_back("w1");
	edt::instance_material_value opened = edt::instance_material_of(scene, services, site());
	BOOST_REQUIRE(opened.error.empty());

	scene.active_world_idx = 1;
	const edt::save_result saved = opened.value.sink(opened.value.value, canonical("transparent"));

	BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);
	BOOST_TEST(records() == 1u);
	BOOST_TEST(scene.world_descs[1].get_root().children.back().overrides.size() == 0u);
}

BOOST_AUTO_TEST_CASE(AWorldThatIsGone_RefusesTheOpenAndTheSave)
{
	scene.world_descs.push_back(scene.world_descs[0]);
	scene.world_names.emplace_back("w1");
	edt::instance_material_site other = site();
	other.world = "w1";
	edt::instance_material_value opened = edt::instance_material_of(scene, services, other);
	BOOST_REQUIRE(opened.error.empty());

	scene.world_names.pop_back();
	scene.world_descs.pop_back();
	BOOST_TEST(!opened.value.sink(opened.value.value, canonical("transparent")).saved);
	other.world = "nowhere";
	BOOST_TEST(!edt::instance_material_of(scene, services, other).error.empty());
}

BOOST_AUTO_TEST_CASE(NoGameLayer_IsRefusedWithAReason)
{
	edt::editor_services none;
	BOOST_TEST(edt::instance_material_of(scene, none, site()).error == "no game layer");
}

BOOST_AUTO_TEST_CASE(ASave_PatchesTheLiveMaterial_AndUndoAndRedoPatchItBack)
{
	const scn::pass_queue before = live_queue();
	edt::instance_material_value opened = edt::instance_material_of(scene, services, site());
	BOOST_REQUIRE(opened.error.empty());
	BOOST_REQUIRE(opened.value.sink(opened.value.value, canonical("transparent")).saved);
	pump();
	BOOST_TEST(patches == 1);
	BOOST_TEST((live_queue() == scn::pass_queue::TRANSPARENT));

	BOOST_REQUIRE(scene.undo());
	pump();
	BOOST_TEST(patches == 2);
	BOOST_TEST((live_queue() == before));

	BOOST_REQUIRE(scene.redo());
	pump();
	BOOST_TEST(patches == 3);
	BOOST_TEST((live_queue() == scn::pass_queue::TRANSPARENT));
}

BOOST_AUTO_TEST_CASE(TheWindow_EditSave_ThenALevelUndo_ARereadMakesTheNextSaveWork)
{
	auto document = window(edt::instance_material_of(scene, services, site()));
	BOOST_REQUIRE(set_queue(*document, "transparent"));
	BOOST_REQUIRE_MESSAGE(document->save().saved, document->save().error);
	BOOST_REQUIRE(records() == 1u);

	BOOST_REQUIRE(scene.undo());
	BOOST_REQUIRE(records() == 0u);
	BOOST_TEST(!document->is_dirty());
	const edt::open_result reread = document->reload();
	BOOST_REQUIRE_MESSAGE(reread.opened, reread.error);
	BOOST_TEST(!document->is_dirty());

	BOOST_REQUIRE(set_queue(*document, "mix"));
	const edt::save_result again = document->save();
	BOOST_REQUIRE_MESSAGE(again.saved, again.error);
	BOOST_REQUIRE(records() == 1u);
	BOOST_TEST(instance().overrides[0].value.as_object().at("queue").as_string() == "mix");
}

BOOST_AUTO_TEST_CASE(TheWindow_WithEdits_KeepsThemWhenTheLevelChanges_RefusesToSave_AndReloadDropsThem)
{
	auto document = window(edt::instance_material_of(scene, services, site()));
	BOOST_REQUIRE(set_queue(*document, "transparent"));
	BOOST_REQUIRE(document->save().saved);
	BOOST_REQUIRE(scene.undo());

	BOOST_REQUIRE(set_queue(*document, "mix"));
	const edt::save_result refused = document->save();
	BOOST_TEST(!refused.saved);
	BOOST_TEST(refused.error.find("reload") != std::string::npos);
	BOOST_TEST(records() == 0u);
	BOOST_TEST(document->is_dirty());

	BOOST_REQUIRE(document->reload().opened);
	BOOST_TEST(!document->is_dirty());
	BOOST_TEST((document->shown().at("queue") != "mix"));
	BOOST_REQUIRE(set_queue(*document, "mix"));
	BOOST_TEST(document->save().saved);
}

BOOST_AUTO_TEST_CASE(TheWindow_AfterUndoAndRedo_RereadsTheRecord)
{
	auto document = window(edt::instance_material_of(scene, services, site()));
	BOOST_REQUIRE(set_queue(*document, "transparent"));
	BOOST_REQUIRE(document->save().saved);
	BOOST_REQUIRE(scene.undo());
	BOOST_REQUIRE(scene.redo());

	BOOST_REQUIRE(document->reload().opened);
	BOOST_TEST(document->shown().at("queue").as_string() == "transparent");
	BOOST_TEST(!document->is_dirty());
}

BOOST_AUTO_TEST_CASE(TheWindow_WhenTheNodeIsGone_ARereadSaysSo_AndTheDocumentKeepsItsValue)
{
	auto document = window(edt::instance_material_of(scene, services, site()));
	scene.world_descs[0].get_root().children.pop_back();

	const edt::open_result reread = document->reload();

	BOOST_TEST(!reread.opened);
	BOOST_TEST(!reread.error.empty());
}

BOOST_AUTO_TEST_CASE(TheLink_OfANodeThatIsGone_BecomesAnOrphan_KeepingItsEdits_AndWritingNothing)
{
	edt::editor_events events;
	edt::document_manager documents(scene, events);
	const std::string material_file = read_file(base_folder() / "a.mat.desc");
	const edt::document_id link = documents.open_instance(window(edt::instance_material_of(scene, services, site())),
		scene.id(), edt::instance_material_anchor(site()));
	BOOST_REQUIRE(link != 0);
	auto& material = static_cast<edt::data_document&>(*documents.find(link));
	BOOST_REQUIRE(set_queue(material, "transparent"));

	edt::follow_instance_material(documents, scene, site(), link);
	BOOST_TEST((documents.link_kind_of(link) == edt::link_kind::instance));

	const prefab_node removed = instance();
	scene.world_descs[0].get_root().children.pop_back();
	edt::follow_instance_material(documents, scene, site(), link);

	BOOST_TEST((documents.link_kind_of(link) == edt::link_kind::orphan));
	BOOST_TEST((documents.orphan_reason_of(link) == edt::orphan_reason::anchor_gone));
	BOOST_TEST(material.is_dirty());
	BOOST_TEST(material.shown().at("queue").as_string() == "transparent");
	BOOST_TEST(read_file(base_folder() / "a.mat.desc") == material_file);
	BOOST_TEST(!material.save().saved);

	// The node comes back (an undo of its removal): the window is the instance's link again and keeps its edits.
	scene.world_descs[0].get_root().children.push_back(removed);
	edt::follow_instance_material(documents, scene, site(), link);

	BOOST_TEST((documents.link_kind_of(link) == edt::link_kind::instance));
	BOOST_TEST(documents.link_parent(link) == scene.id());
	BOOST_TEST(material.is_dirty());
	BOOST_TEST(material.shown().at("queue").as_string() == "transparent");
	BOOST_TEST(material.save().saved);
	BOOST_TEST(records() == 1u);
	documents.shutdown();
}

BOOST_AUTO_TEST_CASE(TheLink_OfACleanWindow_WhoseNodeIsGone_Closes)
{
	edt::editor_events events;
	edt::document_manager documents(scene, events);
	const edt::document_id link = documents.open_instance(window(edt::instance_material_of(scene, services, site())),
		scene.id(), edt::instance_material_anchor(site()));
	BOOST_REQUIRE(link != 0);

	scene.world_descs[0].get_root().children.pop_back();
	edt::follow_instance_material(documents, scene, site(), link);

	BOOST_TEST(documents.find(link) == nullptr);
	BOOST_TEST(!documents.has_link(link));
	documents.shutdown();
}

BOOST_AUTO_TEST_CASE(TheLink_OfACleanWindow_ReadsTheRecordAgain_WhenTheLevelChangesIt)
{
	edt::editor_events events;
	edt::document_manager documents(scene, events);
	auto opened = window(edt::instance_material_of(scene, services, site()));
	BOOST_REQUIRE(set_queue(*opened, "transparent"));
	BOOST_REQUIRE(opened->save().saved);
	const edt::document_id link =
		documents.open_instance(std::move(opened), scene.id(), edt::instance_material_anchor(site()));
	BOOST_REQUIRE(link != 0);
	BOOST_REQUIRE(scene.undo());

	edt::follow_instance_material(documents, scene, site(), link);

	auto& material = static_cast<edt::data_document&>(*documents.find(link));
	BOOST_TEST((documents.link_kind_of(link) == edt::link_kind::instance));
	BOOST_TEST(!material.is_dirty());
	BOOST_TEST((material.shown().at("queue") != "transparent"));
	documents.shutdown();
}

BOOST_AUTO_TEST_CASE(TheWriteBlocker_SaysNothingWhenItCanWrite_ThenPlay_ThenAParentItCannotRead)
{
	auto document = window(edt::instance_material_of(scene, services, site()));
	BOOST_TEST(!edt::instance_write_blocker(scene, *document).has_value());

	scene.set_edits_locked(true);
	const std::optional<std::string> playing = edt::instance_write_blocker(scene, *document);
	BOOST_REQUIRE(playing.has_value());
	BOOST_TEST(playing->find("Play") != std::string::npos);
	scene.set_edits_locked(false);

	edt::instance_material_value broken = edt::instance_material_of(scene, services, site());
	broken.value.value["__parent"] = "res://instance_material_tests/gone.mat.desc";
	auto orphaned = window(std::move(broken));
	const std::optional<std::string> unreadable = edt::instance_write_blocker(scene, *orphaned);
	BOOST_REQUIRE(unreadable.has_value());
	BOOST_TEST(unreadable->find("gone.mat.desc") != std::string::npos);
}

// The record as the level's save writes it: the steps of level_controller::level_file_json.
BOOST_AUTO_TEST_CASE(TheSink_WritesTheRecordAsTheLevelsSaveWritesIt_NoFileIsRead)
{
	edt::instance_material_value opened = edt::instance_material_of(scene, services, site());
	BOOST_REQUIRE(opened.error.empty());
	json::object value = canonical("transparent");
	value["samplers"] = json::array{ nullptr, "res://instance_material_tests/tex.png" };
	scene.level_tag = res::tag{ "res://instance_material_tests/never_written.level.desc" };

	BOOST_REQUIRE(opened.value.sink(opened.value.value, value).saved);

	BOOST_REQUIRE(records() == 1u);
	BOOST_TEST((written_record() == instance().overrides[0].value));
}

BOOST_AUTO_TEST_CASE(TheLimit_RefusesAnotherDifferentMaterial_ButNotTheSameOne_NorAReplaceOfTheOnlyUser)
{
	const auto one = [] { return std::size_t{ 1 }; };
	prefab_node copy = instance();
	copy.node_id = 0xc6;
	copy.name = "Inst2";
	copy.overrides.clear();
	scene.world_descs[0].get_root().children.push_back(copy);
	edt::instance_material_site other = site();
	other.instance = { 0xc6 };
	edt::instance_material_value first = edt::instance_material_of(scene, services, site(), one);
	edt::instance_material_value second = edt::instance_material_of(scene, services, other, one);
	BOOST_REQUIRE(first.error.empty() && second.error.empty());

	BOOST_REQUIRE(first.value.sink(first.value.value, canonical("transparent")).saved);
	const edt::save_result replaced = first.value.sink(canonical("transparent"), canonical("mix"));
	BOOST_TEST(replaced.saved, replaced.error);

	const edt::save_result refused = second.value.sink(second.value.value, canonical("opaque"));
	BOOST_TEST(!refused.saved);
	BOOST_TEST(refused.error.find("editor/instance_material_limit") != std::string::npos);
	BOOST_TEST(scene.world_descs[0].get_root().children.back().overrides.size() == 0u);

	const edt::save_result same = second.value.sink(second.value.value, canonical("mix"));
	BOOST_TEST(same.saved, same.error);
}

BOOST_AUTO_TEST_CASE(TheLimit_Zero_OrNotSet_MeansNone)
{
	const auto none = [] { return std::size_t{ 0 }; };
	edt::instance_material_value first = edt::instance_material_of(scene, services, site(), none);
	BOOST_REQUIRE(first.error.empty());
	BOOST_TEST(first.value.sink(first.value.value, canonical("transparent")).saved);
	BOOST_TEST(first.value.sink(canonical("transparent"), canonical("mix")).saved);
}

BOOST_AUTO_TEST_CASE(TheProblemsRow_AppearsForAnUnreadableParent_GoesWhenAReReadMakesItReadable_AndTheScopeIsDropped)
{
	edt::instance_material_value broken = edt::instance_material_of(scene, services, site());
	broken.value.value["__parent"] = "res://instance_material_tests/later.mat.desc";
	auto document = window(std::move(broken));
	const res::tag level{ "res://instance_material_tests/w0.level.desc" };

	const std::vector<res::diagnostic> rows = edt::instance_chain_rows(*document, level);
	BOOST_REQUIRE(rows.size() == 1u);
	BOOST_TEST(rows[0].resource == level.view());
	BOOST_TEST(rows[0].reason.find("later.mat.desc") != std::string::npos);

	edt::problem_list problems;
	edt::desc_problem_publisher publisher;
	publisher.report(problems, "instance node:c5", rows);
	BOOST_TEST(problems.size() == 1u);

	// A re-read takes the record of the level, whose parent is the prefab's material: readable.
	BOOST_REQUIRE(document->reload().opened);
	BOOST_TEST(edt::instance_chain_rows(*document, level).empty());
	publisher.report(problems, "instance node:c5", edt::instance_chain_rows(*document, level));
	BOOST_TEST(problems.size() == 0u);
}

BOOST_AUTO_TEST_CASE(TheRevert_DropsOnlyTheWindowsEdits_TheLevelAndItsHistoryAreNotTouched)
{
	auto document = window(edt::instance_material_of(scene, services, site()));
	scene.mark_clean();
	const std::uint64_t generation = scene.generation();
	BOOST_REQUIRE(set_queue(*document, "transparent"));
	BOOST_REQUIRE(document->is_dirty());

	BOOST_REQUIRE(document->reload().opened);

	BOOST_TEST(!document->is_dirty());
	BOOST_TEST(records() == 0u);
	BOOST_TEST(scene.generation() == generation);
	BOOST_TEST(!scene.is_dirty());
}

BOOST_AUTO_TEST_CASE(TheWindow_KnowsTheLevelChangedItsRecord_UntilItIsReadAgain)
{
	auto document = window(edt::instance_material_of(scene, services, site()));
	BOOST_TEST(!document->embedded_stale());
	BOOST_REQUIRE(set_queue(*document, "transparent"));
	BOOST_REQUIRE(document->save().saved);
	BOOST_TEST(!document->embedded_stale(), "its own save is not a change");

	BOOST_REQUIRE(scene.undo());
	BOOST_TEST(document->embedded_stale());
	BOOST_TEST(edt::status_of(*document).record_changed);

	BOOST_REQUIRE(document->reload().opened);
	BOOST_TEST(!document->embedded_stale());
	BOOST_TEST(!edt::status_of(*document).record_changed);
}

BOOST_AUTO_TEST_CASE(TheWindowIsStale_WhenTheNodeIsGone_AndAFailedReloadKeepsItsEditsAndItsStaleness)
{
	auto document = window(edt::instance_material_of(scene, services, site()));
	BOOST_REQUIRE(set_queue(*document, "transparent"));
	scene.world_descs[0].get_root().children.pop_back();

	BOOST_TEST(document->embedded_stale());
	BOOST_TEST(!document->reload().opened);
	BOOST_TEST(document->embedded_stale());
	BOOST_TEST(document->is_dirty());
}

BOOST_AUTO_TEST_CASE(TheWindowIsNotStale_WhenTheLevelChangesElsewhere_OrWithoutAStaleCheck)
{
	auto document = window(edt::instance_material_of(scene, services, site()));
	prefab_node other;
	other.name = "Other";
	other.node_id = 0x600;
	scene.world_descs[0].get_root().children.push_back(other);
	scene.commit("Add node");
	BOOST_TEST(!document->embedded_stale());

	edt::instance_material_value plain = edt::instance_material_of(scene, services, site());
	plain.value.stale = {};
	auto unchecked = window(std::move(plain));
	scene.world_descs[0].get_root().children.erase(scene.world_descs[0].get_root().children.begin());
	BOOST_TEST(!unchecked->embedded_stale());
}

BOOST_AUTO_TEST_CASE(InstancePathOf_GivesTheIdsFromTheWorldRoot_AndNothingForAnIdOutsideTheActiveWorld)
{
	prefab_node group;
	group.name = "Group";
	group.node_id = 0x700;
	prefab_node nested;
	nested.name = "Nested";
	nested.node_id = 0x701;
	group.children.push_back(nested);
	scene.world_descs[0].get_root().children.push_back(group);

	BOOST_TEST((edt::instance_path_of(scene, INST_ID) == std::vector<std::uint64_t>{ INST_ID }));
	BOOST_TEST((edt::instance_path_of(scene, 0x701) == std::vector<std::uint64_t>{ 0x700, 0x701 }));
	BOOST_TEST(edt::instance_path_of(scene, MESH_ID).empty());
	BOOST_TEST(edt::instance_path_of(scene, 0x9999).empty());

	edt::scene_document no_world;
	BOOST_TEST(edt::instance_path_of(no_world, INST_ID).empty());
}

BOOST_AUTO_TEST_CASE(TheInspectorOffersEdit_OnlyForTheMaterialOfAMeshNodeOfAnInstance)
{
	BOOST_TEST(edt::offers_open_material("mesh_node_desc", true, true, "/material"));
	BOOST_TEST(!edt::offers_open_material("skinning_desc", true, true, "/material"));
	BOOST_TEST(!edt::offers_open_material("mesh_node_desc", false, true, "/material"));
	BOOST_TEST(!edt::offers_open_material("mesh_node_desc", true, false, "/material"));
	BOOST_TEST(!edt::offers_open_material("mesh_node_desc", true, true, "/geometry"));
}

namespace {

// The material's window opened from the asset browser, and the instance window's view of it (#1574): the host's
// open_parent, which gives the unsaved own values of an open, dirty document of the file.
struct open_base
{
	explicit open_base(instance_fixture& fixture)
	{
		edt::desc_file_layout layout;
		layout.top_layer = [] { return std::filesystem::absolute("./res"); };
		layout.layers = [] { return std::vector<std::filesystem::path>{ std::filesystem::absolute("./res") }; };
		layout.open_level_files = [] { return std::vector<std::string>{}; };
		document = std::make_unique<edt::data_document>(fixture.services, layout);
		const edt::open_result opened = document->open(res::tag{ BASE_MATERIAL });
		BOOST_REQUIRE_MESSAGE(opened.opened, opened.error);
	}

	void show_in(edt::data_document& below)
	{
		below.set_open_parents([this](const res::tag& file) -> const json::object* {
			if (file.view() != std::string_view{ BASE_MATERIAL } || !document || !document->is_dirty()) return nullptr;
			return &document->own();
		});
		below.refresh_parents();
	}

	std::unique_ptr<edt::data_document> document;
};

bool set_field(edt::data_document& document, std::string_view key, std::string_view value)
{
	return document.edit([key, value](json::value& shown) {
		shown.as_object()[key] = std::string(value);
		return true;
	});
}

}

BOOST_AUTO_TEST_CASE(AnUnsavedEditOfTheAssetWindow_IsShownByTheInstanceWindowAsInherited_UntilItIsReverted)
{
	open_base base(*this);
	auto document = window(edt::instance_material_of(scene, services, site()));
	base.show_in(*document);
	BOOST_TEST(document->unsaved_parents().empty());
	const std::string from_disk{ document->shown().at("queue").as_string() };
	BOOST_REQUIRE(from_disk != "transparent");

	BOOST_REQUIRE(set_queue(*base.document, "transparent"));
	document->refresh_parents();

	BOOST_TEST(document->shown().at("queue").as_string() == "transparent");
	BOOST_REQUIRE(document->unsaved_parents().size() == 1u);
	BOOST_TEST(document->unsaved_parents()[0].view() == std::string_view{ BASE_MATERIAL });
	BOOST_TEST(edt::status_of(*document).unsaved_parents == BASE_MATERIAL);
	BOOST_TEST(!document->inherited().contains("queue"), "the files' chain is the disk's");
	BOOST_TEST(!document->is_dirty());

	BOOST_REQUIRE(base.document->reload().opened);
	document->refresh_parents();

	BOOST_TEST(document->shown().at("queue").as_string() == from_disk);
	BOOST_TEST(document->unsaved_parents().empty());
	BOOST_TEST(!document->is_dirty());
}

BOOST_AUTO_TEST_CASE(AnUnsavedEditOfTheAssetWindow_IsGoneFromTheInstanceWindow_WhenTheAssetIsClosedWithoutSaving)
{
	open_base base(*this);
	auto document = window(edt::instance_material_of(scene, services, site()));
	base.show_in(*document);
	const std::string from_disk{ document->shown().at("queue").as_string() };
	BOOST_REQUIRE(set_queue(*base.document, "transparent"));
	document->refresh_parents();
	BOOST_REQUIRE(document->shown().at("queue").as_string() == "transparent");

	base.document.reset();
	document->refresh_parents();

	BOOST_TEST(document->shown().at("queue").as_string() == from_disk);
	BOOST_TEST(document->unsaved_parents().empty());
}

BOOST_AUTO_TEST_CASE(SaveToInstance_UnderAnUnsavedAsset_WritesNothingOfTheAssetsEdits_AndKeepsAnOwnValueEqualToThem)
{
	open_base base(*this);
	auto document = window(edt::instance_material_of(scene, services, site()));
	base.show_in(*document);
	BOOST_REQUIRE(set_queue(*document, "mix"));
	BOOST_REQUIRE(set_queue(*base.document, "transparent"));
	BOOST_REQUIRE(set_field(*base.document, "render_mode", "LINE"));
	document->refresh_parents();
	BOOST_REQUIRE(document->shown().at("render_mode").as_string() == "LINE");

	// Set to what the open asset has now: it stays the instance's own, the file under it does not have it.
	BOOST_REQUIRE(set_queue(*document, "transparent"));
	const edt::save_result saved = document->save();

	BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);
	BOOST_REQUIRE(records() == 1u);
	const json::object& record = instance().overrides[0].value.as_object();
	BOOST_TEST(record.at("queue").as_string() == "transparent");
	BOOST_TEST(!record.contains("render_mode"));
	base.document.reset();
	document->refresh_parents();
	BOOST_TEST(document->shown().at("queue").as_string() == "transparent");
}

BOOST_AUTO_TEST_CASE(AValueSetBackToTheFilesOne_StaysOwn_WhileTheOpenAssetShowsAnother)
{
	open_base base(*this);
	auto document = window(edt::instance_material_of(scene, services, site()));
	base.show_in(*document);
	const std::string from_disk{ document->shown().at("queue").as_string() };
	BOOST_REQUIRE(set_queue(*base.document, "transparent"));
	document->refresh_parents();
	BOOST_REQUIRE(document->shown().at("queue").as_string() == "transparent");

	BOOST_REQUIRE(set_queue(*document, from_disk));

	BOOST_TEST(document->own().contains("queue"));
	BOOST_TEST(document->shown().at("queue").as_string() == from_disk);
	base.document.reset();
	document->refresh_parents();
	BOOST_TEST(document->shown().at("queue").as_string() == from_disk);
}

BOOST_AUTO_TEST_CASE(TheAssetSaved_TheInstanceWindowShowsTheSavedValue_ReadFromTheFile)
{
	open_base base(*this);
	auto document = window(edt::instance_material_of(scene, services, site()));
	base.show_in(*document);
	BOOST_REQUIRE(set_queue(*base.document, "transparent"));
	document->refresh_parents();
	if (base.document->needs_version_confirmation()) base.document->confirm_version_write();

	const edt::save_result saved = base.document->save();
	document->refresh_parents();

	BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);
	BOOST_TEST(document->unsaved_parents().empty());
	BOOST_TEST(document->shown().at("queue").as_string() == "transparent");
	BOOST_REQUIRE(document->inherited().contains("queue"));
	BOOST_TEST(document->inherited().at("queue").as_string() == "transparent");
	BOOST_TEST(!document->is_dirty());
}

BOOST_AUTO_TEST_CASE(AResetUnderAnUnsavedAsset_ShowsTheAssetsEdit_AndTheFilesValueOnceTheAssetIsGone)
{
	open_base base(*this);
	auto document = window(edt::instance_material_of(scene, services, site()));
	base.show_in(*document);
	const std::string from_disk{ document->shown().at("queue").as_string() };
	BOOST_REQUIRE(set_queue(*document, "mix"));
	BOOST_REQUIRE(set_queue(*base.document, "transparent"));
	document->refresh_parents();

	BOOST_REQUIRE(document->edit_marked([](json::value&, const edt::schema_ui::field_origin& origin) {
		origin.requests.resets.push_back("/queue");
		return false;
	}));

	BOOST_TEST(!document->own().contains("queue"));
	BOOST_TEST(document->shown().at("queue").as_string() == "transparent");
	base.document.reset();
	document->refresh_parents();
	BOOST_TEST(document->shown().at("queue").as_string() == from_disk);
}

// M3.5 acceptance (EPIC-82, #1397): what a window opened from the context and one opened from the asset browser write.

BOOST_AUTO_TEST_CASE(Acceptance_AWindowOpenedFromTheContext_SavesToTheInstance_TheMaterialFileKeepsItsBytes)
{
	const std::string file_before = base_file_text();
	BOOST_REQUIRE(!file_before.empty());
	auto document = window(edt::instance_material_of(scene, services, site()));
	BOOST_REQUIRE(set_queue(*document, "transparent"));

	const edt::save_result saved = document->save();

	BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);
	BOOST_REQUIRE(records() == 1u);
	BOOST_TEST(instance().overrides[0].path == "/material");
	BOOST_TEST(instance().overrides[0].value.as_object().at("queue").as_string() == "transparent");
	BOOST_TEST(base_file_text() == file_before);
}

BOOST_AUTO_TEST_CASE(Acceptance_AWindowOpenedFromTheAssetBrowser_SavesToTheFile_TheInstanceGetsNoRecord)
{
	auto asset = asset_window();
	auto instance_window = window(edt::instance_material_of(scene, services, site()));
	BOOST_TEST(asset->source().view() == std::string_view{ BASE_MATERIAL });
	BOOST_TEST(instance_window->source().view().empty());
	BOOST_REQUIRE(set_queue(*asset, "transparent"));
	// The file has no __version: it opens migrated, and its first save asks to write the new version.
	BOOST_TEST(asset->needs_version_confirmation());
	asset->confirm_version_write();

	const edt::save_result saved = asset->save();
	rs->signal_changed(res::tag{ BASE_MATERIAL });
	pump();

	BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);
	BOOST_TEST(json::parse(base_file_text()).at("queue").as_string() == "transparent");
	BOOST_TEST(records() == 0u);
	BOOST_REQUIRE(instance_window->inherited().contains("queue"));
	BOOST_TEST(instance_window->inherited().at("queue").as_string() == "transparent");
	BOOST_TEST(instance_window->shown().at("queue").as_string() == "transparent");
	BOOST_TEST(!instance_window->own().contains("queue"));
}

BOOST_AUTO_TEST_CASE(Acceptance_TheBaseFileChangedOnDisk_TheInstanceWindowShowsItsNewValue_AndKeepsItsOwnEdits)
{
	auto document = window(edt::instance_material_of(scene, services, site()));
	BOOST_REQUIRE(set_queue(*document, "transparent"));

	std::ofstream(base_folder() / "a.mat.desc", std::ios::binary)
		<< R"({ "__type": "material_desc", "render_mode": "TRIANGLE" })";
	rs->signal_changed(res::tag{ BASE_MATERIAL });
	pump();

	BOOST_TEST(document->chain_problem().empty(), document->chain_problem());
	BOOST_REQUIRE(document->inherited().contains("render_mode"));
	BOOST_TEST(document->inherited().at("render_mode").as_string() == "TRIANGLE");
	BOOST_TEST(document->shown().at("queue").as_string() == "transparent");
	BOOST_TEST(document->is_dirty());
}

BOOST_AUTO_TEST_CASE(Acceptance_ARecordWithAParentThatIsGone_IsWrittenByTheLevelsSaveAsItWas)
{
	json::object value = canonical("transparent");
	value["__parent"] = "res://instance_material_tests/gone.mat.desc";
	edt::override_edit::set_whole_value(instance(), std::span<const std::uint64_t>(&MESH_ID, 1), "mesh", "/material",
		json::value(value), descs->current_version("mesh_node_desc"));
	const std::string before = json::serialize(instance().overrides[0].value);

	const auto level = load<scn::level_desc>(put("gone.level.desc", json::serialize(written_level(scene.world_descs))));
	BOOST_REQUIRE(level);
	const auto world = level->get_worlds().at(0).get_sync();
	BOOST_REQUIRE(world);
	const auto& children = world->get_root().children;
	const auto read = std::ranges::find(children, INST_ID, &prefab_node::node_id);
	BOOST_REQUIRE(read != children.end());
	BOOST_REQUIRE(read->overrides.size() == 1u);
	BOOST_TEST(json::serialize(read->overrides[0].value) == before);
	BOOST_TEST(json::serialize(instance().overrides[0].value) == before);
}

BOOST_AUTO_TEST_CASE(Acceptance_ALevelSavedWithAnInstanceMaterial_IsReadBackToTheSameBytesAndTheSameMaterial)
{
	auto document = window(edt::instance_material_of(scene, services, site()));
	BOOST_REQUIRE(set_queue(*document, "transparent"));
	BOOST_REQUIRE(document->save().saved);
	pump();
	const res::tag live_material = deep.get<scn::material_desc_component>(live_mesh()).mlt_desc.get_tag();
	BOOST_TEST(live_material.view().starts_with("memory://"));
	const std::string saved = json::serialize(written_level(scene.world_descs));
	scene.level_tag = res::tag{ "res://instance_material_tests/saved.level.desc" };
	BOOST_TEST(json::serialize(written_level(scene.world_descs)) == saved,
		"the level's own tag does not change its bytes");
	std::ofstream(base_folder() / "saved.level.desc", std::ios::binary) << saved;
	const std::string on_disk = read_text(base_folder() / "saved.level.desc");
	BOOST_REQUIRE(on_disk == saved);

	const auto level = load<scn::level_desc>(res::tag{ "res://instance_material_tests/saved.level.desc" });
	BOOST_REQUIRE(level);
	BOOST_REQUIRE(level->get_worlds().size() == 1u);
	const auto world = level->get_worlds()[0].get_sync();
	BOOST_REQUIRE(world);
	const std::vector<scn::world_desc> read_back{ *world };

	BOOST_TEST(json::serialize(written_level(read_back)) == on_disk);
	entt::registry again;
	const entt::entity root = again.create();
	scn::spawn_world(*assembler, again, root, read_back[0], "w0", res::tag{});
	pump();
	const entt::entity mesh = scn::node_index::get(again).find(std::vector<std::uint64_t>{ INST_ID, MESH_ID });
	BOOST_REQUIRE(again.valid(mesh));
	BOOST_TEST(again.get<scn::material_desc_component>(mesh).mlt_desc.get_tag().view() == live_material.view());
	again.clear();
}

// #1403 (EPIC-82 8.1): a reference of an instance material (its shader, a desc_ref) is saved as {guid, path}. The
// window's save writes the record as the level's save writes it (asset_reference_normalizer), so the level read back
// gives the same bytes and the same material. Without the normalizer the record would keep the path string, and the
// memory tag, made from the value's bytes, would change when the level is read back.
BOOST_AUTO_TEST_CASE(Acceptance_AReferenceOfAnInstanceMaterial_IsSavedAsGuidAndPath_AndReadsBackTheSame)
{
	const std::string shader = "res://instance_material_tests/s.shader.desc";
	const std::optional<res::asset_id> guid = res::asset_id_from_text("3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f");
	BOOST_REQUIRE(guid.has_value());
	std::ofstream(base_folder() / "s.shader.desc", std::ios::binary) << R"({"__type":"shader_desc"})";
	auto index = std::make_shared<one_asset_index>();
	index->id = *guid;
	index->path = res::tag{ shader };
	rs->set_asset_index(index);
	struct index_reset
	{
		res::resource_system& resources;
		~index_reset() { resources.set_asset_index(nullptr); }
	} reset{ *rs };

	auto document = window(edt::instance_material_of(scene, services, site()));
	BOOST_REQUIRE(document->edit([&shader](json::value& shown) {
		shown.as_object()["shader"] = shader;
		return true;
	}));
	const edt::save_result saved_window = document->save();
	BOOST_REQUIRE_MESSAGE(saved_window.saved, saved_window.error);

	BOOST_REQUIRE(records() == 1u);
	const json::value& in_record = instance().overrides[0].value.as_object().at("shader");
	BOOST_REQUIRE_MESSAGE(in_record.is_object(), "the record holds " + json::serialize(in_record));
	const std::optional<res::reference> recorded = res::reference_from_json(in_record);
	BOOST_REQUIRE(recorded.has_value());
	BOOST_TEST(recorded->path.view() == std::string_view{ shader });
	BOOST_TEST((recorded->guid == *guid));
	pump();
	const res::tag live_material = deep.get<scn::material_desc_component>(live_mesh()).mlt_desc.get_tag();
	BOOST_TEST(live_material.view().starts_with("memory://"));

	const std::string saved = json::serialize(written_level(scene.world_descs));
	std::ofstream(base_folder() / "saved_reference.level.desc", std::ios::binary) << saved;
	const std::string on_disk = read_file(base_folder() / "saved_reference.level.desc");
	BOOST_REQUIRE(on_disk == saved);
	const json::value written = written_record().as_object().at("shader");
	BOOST_REQUIRE_MESSAGE(written.is_object(), "the file holds " + json::serialize(written));
	BOOST_TEST(json::serialize(written) == json::serialize(in_record));

	const auto level = load<scn::level_desc>(res::tag{ "res://instance_material_tests/saved_reference.level.desc" });
	BOOST_REQUIRE(level);
	BOOST_REQUIRE(level->get_worlds().size() == 1u);
	const auto world = level->get_worlds()[0].get_sync();
	BOOST_REQUIRE(world);
	const std::vector<scn::world_desc> read_back{ *world };
	BOOST_TEST(json::serialize(written_level(read_back)) == on_disk);

	entt::registry again;
	const entt::entity root = again.create();
	scn::spawn_world(*assembler, again, root, read_back[0], "w0", res::tag{});
	pump();
	const entt::entity mesh = scn::node_index::get(again).find(std::vector<std::uint64_t>{ INST_ID, MESH_ID });
	BOOST_REQUIRE(again.valid(mesh));
	BOOST_TEST(again.get<scn::material_desc_component>(mesh).mlt_desc.get_tag().view() == live_material.view());
	again.clear();
}

// #1403 (EPIC-82 8.4): a drag of a value in an instance window is a run of edits. None reaches the level, the live
// entity or the material file before Save to instance, the run is one step of the window's history, and the preview
// draws every step.
BOOST_AUTO_TEST_CASE(Acceptance_ADragInAnInstanceWindow_WritesTheNodeOnlyOnSave_AndThePreviewDrawsTheWorkingCopy)
{
	const std::string file_before = base_file_text();
	const scn::pass_queue live_before = live_queue();
	auto document = window(edt::instance_material_of(scene, services, site()));
	scene.mark_clean();
	const std::uint64_t generation = scene.generation();
	const json::value shown_before = document->shown();
	edt::material_window_model model(*document, services);
	edt::material_preview_content preview(*document, model, services);
	BOOST_REQUIRE((preview.update() == edt::preview_content::state::changed));
	const auto previewed_queue = [&] {
		const auto copy = ram->files.find(preview.material_tag());
		BOOST_REQUIRE(copy != ram->files.end());
		const std::string text(reinterpret_cast<const char*>(copy->second.data()), copy->second.size());
		const json::object material = json::parse(text).as_object();
		return material.contains("queue") ? std::string(material.at("queue").as_string()) : std::string{};
	};

	for (const std::string_view step : { "transparent", "mix", "transparent" }) {
		BOOST_REQUIRE(set_queue(*document, step));
		BOOST_TEST((preview.update() == edt::preview_content::state::changed));
		BOOST_TEST(previewed_queue() == step);
		pump();
		BOOST_TEST(records() == 0u);
		BOOST_TEST(scene.generation() == generation);
		BOOST_TEST(!scene.is_dirty());
		BOOST_TEST(patches == 0);
		BOOST_TEST((live_queue() == live_before));
	}
	BOOST_TEST(base_file_text() == file_before);

	document->commit_pending();
	BOOST_REQUIRE(document->next_undo_entry().has_value());
	BOOST_REQUIRE(document->undo());
	BOOST_TEST(json::serialize(document->shown()) == json::serialize(shown_before));
	BOOST_TEST(!document->next_undo_entry().has_value());
	BOOST_REQUIRE(document->redo());
	BOOST_TEST(document->shown().at("queue").as_string() == "transparent");

	const edt::save_result saved = document->save();
	BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);
	BOOST_TEST(scene.generation() == generation + 1);
	BOOST_REQUIRE(records() == 1u);
	BOOST_TEST(instance().overrides[0].value.as_object().at("queue").as_string() == "transparent");
	pump();
	BOOST_TEST(patches == 1);
	BOOST_TEST((live_queue() == scn::pass_queue::TRANSPARENT));
	BOOST_TEST(base_file_text() == file_before);
}

BOOST_AUTO_TEST_CASE(SaveAll_WritesAWindowUnderTheLevelBeforeTheLevel_SoItsEditReachesTheFile)
{
	edt::editor_events events;
	edt::document_manager documents(scene, events);
	scene.level_tag = res::tag::make("levels/x.desc");
	const edt::document_id link = documents.open_instance(window(edt::instance_material_of(scene, services, site())), scene.id(), edt::instance_material_anchor(site()));
	BOOST_REQUIRE(link != 0);
	auto& material = static_cast<edt::data_document&>(*documents.find(link));
	BOOST_REQUIRE(set_queue(material, "transparent"));

	bool window_clean_when_level_written = false;
	edt::save_all_scene_ports ports;
	ports.level_path = [] { return std::string{ "levels/x.desc" }; };
	ports.quick_save = [&] {
		window_clean_when_level_written = !material.is_dirty();
		scene.mark_clean();
		return true;
	};
	const edt::save_all_report report = edt::save_all_write(documents, ports);

	BOOST_TEST(window_clean_when_level_written, "the window wrote into the level before the level was written");
	BOOST_TEST(report.saved.size() == 2u);
	BOOST_TEST(report.failed.empty());
	documents.shutdown();
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_AUTO_TEST_SUITE(EdtInstanceAgentSave)

// editor.save of an instance link (EPIC-82 14, #1405) on the real link: the window of the record and its sink, the level's manager.
struct agent_save_fixture : instance_fixture
{
	agent_save_fixture()
	{
		edt::instance_material_value opened = edt::instance_material_of(scene, services, site());
		BOOST_REQUIRE(opened.error.empty());
		link_window = window(std::move(opened));
		edt::data_document* raw = link_window.get();
		link = documents.open_instance(std::move(link_window), scene.id(), edt::instance_material_anchor(site()));
		window_of_link = raw;
		edt::nested_edit_ports ports{ .documents = documents };
		ports.instance_save_refusal = [this](edt::document_id id) { return edt::instance_save_refusal_of(scene, documents, id); };
		edt::register_nested_edit_commands(commands, std::move(ports), registrations);
		scene.mark_clean();
	}

	cmd::result save(const cmd::origin& from = cmd::origin::agent("s1"))
	{
		return commands.invoke("editor.save", json::parse(R"({"target":"instance","document":)" + std::to_string(link) + "}"), from);
	}

	edt::editor_events events;
	edt::document_manager documents{ scene, events };
	cmd::command_registry commands;
	std::vector<edt::registration> registrations;
	std::unique_ptr<edt::data_document> link_window;
	edt::data_document* window_of_link = nullptr;
	edt::document_id link = 0;
};

BOOST_FIXTURE_TEST_CASE(EditorSave_WritesTheRecordIntoTheNode_OneStepOfTheHistory_AndUndoTakesItBack, agent_save_fixture)
{
	BOOST_REQUIRE(set_queue(*window_of_link, "transparent"));
	const cmd::result saved = save();
	BOOST_REQUIRE_MESSAGE(saved.ok, saved.error);
	BOOST_TEST(saved.value.at("saved").as_bool());
	BOOST_TEST(!saved.value.at("dirty").as_bool());
	BOOST_TEST(scene.is_dirty());
	BOOST_REQUIRE(records() == 1u);
	BOOST_TEST(instance().overrides[0].value.as_object().at("queue").as_string() == "transparent");
	BOOST_REQUIRE(scene.undo());
	BOOST_TEST(records() == 0u);
}

BOOST_FIXTURE_TEST_CASE(EditorSave_OfAnAgent_MarksTheLevel_AndAnswersChangedByAgent, agent_save_fixture)
{
	BOOST_REQUIRE(set_queue(*window_of_link, "transparent"));
	const cmd::origin agent = cmd::origin::agent("s1");
	const std::uint64_t group = scene.history().begin_group("Agent session", agent);
	const cmd::result saved = save(agent);
	scene.history().end_group(group);
	BOOST_REQUIRE_MESSAGE(saved.ok, saved.error);
	BOOST_TEST(scene.has_agent_changes());
	BOOST_TEST(saved.value.at("changed_by_agent").as_bool() == window_of_link->has_agent_changes());
}

BOOST_FIXTURE_TEST_CASE(EditorSave_ARecordThatChangedInTheLevel_IsStale_AndWritesNothing, agent_save_fixture)
{
	BOOST_REQUIRE(set_queue(*window_of_link, "transparent"));
	edt::override_edit::set_whole_value(instance(), std::span<const std::uint64_t>(&MESH_ID, 1), "mesh", "/material", json::value(canonical("mix")),
		descs->current_version("mesh_node_desc"));
	const cmd::result refused = save();
	BOOST_TEST(refused.code == cmd::codes::stale);
	BOOST_TEST(instance().overrides[0].value.as_object().at("queue").as_string() == "mix");
}

BOOST_FIXTURE_TEST_CASE(EditorSave_WhileThePlayLocksTheLevel_IsDisabled, agent_save_fixture)
{
	BOOST_REQUIRE(set_queue(*window_of_link, "transparent"));
	scene.set_edits_locked(true);
	const std::optional<edt::save_refusal> refusal = edt::instance_save_refusal_of(scene, documents, link);
	scene.set_edits_locked(false);
	BOOST_REQUIRE(refusal.has_value());
	BOOST_TEST(refusal->code == "disabled");
	BOOST_TEST(records() == 0u);
}

BOOST_FIXTURE_TEST_CASE(TheRefusalOfASave_IsInvalidArgsForALinkThatIsNoRecordOfTheLevel, agent_save_fixture)
{
	BOOST_TEST(edt::instance_save_refusal_of(scene, documents, 987654)->code == cmd::codes::invalid_args);
	BOOST_TEST(edt::instance_save_refusal_of(scene, documents, scene.id())->code == cmd::codes::invalid_args);
	const edt::document_id other = documents.open_instance(window(edt::instance_material_of(scene, services, site())), link, "nested");
	BOOST_TEST(edt::instance_save_refusal_of(scene, documents, other)->code == cmd::codes::invalid_args);
	BOOST_TEST(!edt::instance_save_refusal_of(scene, documents, link).has_value());
}

// EPIC-82 14 (#1405), the file under an open link changed by an edit of the file (desc.*, the person, git): the link reads the new inherited values
// and its own edits and its save go on.
BOOST_FIXTURE_TEST_CASE(TheBaseFileChangedOnDisk_IsSeenByTheLink_AndTheEditorSaveStillWorks, agent_save_fixture)
{
	std::ofstream(instance_files::base_folder() / "a.mat.desc", std::ios::binary | std::ios::trunc) << R"({ "__type": "material_desc", "queue": "transparent" })";
	rs->signal_changed(res::tag::make("instance_material_tests/a.mat.desc"));
	pump();
	BOOST_TEST(window_of_link->base().at("queue").as_string() == "transparent");

	BOOST_REQUIRE(set_queue(*window_of_link, "mix"));
	const cmd::result saved = save();
	BOOST_REQUIRE_MESSAGE(saved.ok, saved.error);
	BOOST_REQUIRE(records() == 1u);
	BOOST_TEST(instance().overrides[0].value.as_object().at("queue").as_string() == "mix");
}

// EPIC-82 14 (#1405): what a save of the link writes is an edit of the level by whoever made it: an agent's is marked "changed by agent".
BOOST_FIXTURE_TEST_CASE(TheSink_AnAgentsSaveIsMarkedChangedByAgent_ThePersonsIsNot, instance_fixture)
{
	edt::instance_material_value opened = edt::instance_material_of(scene, services, site());
	BOOST_REQUIRE(opened.error.empty());
	const edt::save_result by_person = opened.value.sink(opened.value.value, canonical("transparent"));
	BOOST_REQUIRE_MESSAGE(by_person.saved, by_person.error);
	BOOST_TEST(!scene.has_agent_changes());

	const cmd::origin agent = cmd::origin::agent("s1");
	const std::uint64_t group = scene.history().begin_group("Agent session", agent);
	{
		edt::edit_origin_scope scope(scene, agent);
		const edt::save_result by_agent = opened.value.sink(canonical("transparent"), canonical("mix"));
		BOOST_REQUIRE_MESSAGE(by_agent.saved, by_agent.error);
	}
	scene.history().end_group(group);
	BOOST_TEST(scene.has_agent_changes());
	scene.accept_agent_changes();
	BOOST_TEST(!scene.has_agent_changes());
}

BOOST_AUTO_TEST_SUITE_END()
