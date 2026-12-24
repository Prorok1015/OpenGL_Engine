#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "edt_data_document.h"
#include "edt_desc_problems.h"
#include "edt_inspector_panel.h"
#include "edt_inspector_target.h"
#include "edt_instance_material.h"
#include "edt_instance_material_problems.h"
#include "edt_save_all.h"
#include "edt_instance_material_save.h"
#include "edt_nested_edit_commands.h"
#include "edt_override_edit.h"
#include "edt_prefab_close.h"
#include "edt_prefab_document.h"
#include "edt_scene_document.h"
#include <snk/editor/edt_asset_kind_registry.h>
#include <snk/editor/edt_document_manager.h>
#include <snk/editor/edt_problem_list.h>
#include <snk/editor/edt_editor_events.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/resource/resolvers/res_vfs_resolver.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_hot_reload_manager.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <boost/json/parse.hpp>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

// #1403 (EPIC-82 c, PR 3c-1): the material of a node of a prefab instance that sits inside ANOTHER prefab: the record lives in the working copy of
// that prefab document, a save is one step of its history.

namespace {

namespace fs = std::filesystem;
namespace json = boost::json;
using prefab_node = scn::prefab_desc::prefab_node;

constexpr std::uint64_t CARD_ID = 0xc5;
constexpr std::uint64_t MESH_ID = 0xe1;

constexpr const char* PREVIEW_TEMPLATE = R"({
	"__type": "world_desc", "__version": 5, "name": "__prefab_preview", "systems": [],
	"components": { "anchor": { "__type": "anchor_desc", "__version": 1 } },
	"children": [
		{ "__id": "09705f78a49797f0", "name": "PrefabLight",
		  "components": { "directional_light_desc": { "__type": "directional_light_desc", "__version": 1 } } }
	]
})";


constexpr const char* MODEL = R"({ "__type": "prefab_desc", "__version": 5, "name": "model", "children": [
	{ "__id": "00000000000000e1", "name": "mesh", "components": {
		"mesh": { "__type": "mesh_node_desc", "vx_end": 3, "ind_end": 3, "material": "res://cards/a.mat.desc" } } } ] })";

constexpr const char* OUTER = R"({ "__type": "prefab_desc", "__version": 5, "name": "outer", "children": [
	{ "__id": "00000000000000c5", "name": "Card", "components": {
		"inst": { "__type": "prefab_desc", "__version": 5, "__parent": "res://cards/model.prefab.desc" } } } ] })";

struct prefab_host_fixture : test_util::scene_env
{
	prefab_host_fixture()
	{
		fs::create_directories(res_root / "cards");
		fs::create_directories(lower);
		write("cards/a.mat.desc", std::format(R"({{ "__type": "material_desc", "__version": {} }})", descs->current_version("material_desc")));
		write("cards/model.prefab.desc", MODEL);
		write("cards/outer.prefab.desc", OUTER);
		rs->unregistrate_resolver(res::tag::default_protocol());
		rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ lower, res_root },
			res::mount_access::read_write, res::write_policy::allow_all());
		auto& edt_ram = rs->registrate_resolver<test_util::ram_resolver>("edt");
		edt_ram.store(res::tag("edt://templates/prefab_preview.desc"), test_util::to_bytes(PREVIEW_TEMPLATE));

		hot = std::make_shared<scn::hot_reload_manager>(*assembler, *rs);
		mgr = std::make_shared<scn::context_manager>(*rs, *assembler, sf, hot);
		services.ctx_manager = mgr;
		services.base_descs = descs.get();
		services.base_resources = rs.get();
		services.base_assembler = assembler.get();
		services.base_sfactory = &sf;
		document = std::make_unique<edt::prefab_document>(services);
		document->assign_id(7);
		document->set_files(files());
		document->open(outer);
		BOOST_REQUIRE(document->is_open());
	}

	~prefab_host_fixture()
	{
		document.reset();
		rs->unregistrate_resolver(res::tag::default_protocol());
	}

	edt::desc_file_layout files() const
	{
		edt::desc_file_layout layout;
		layout.top_layer = [this] { return res_root; };
		layout.layers = [this] { return std::vector<fs::path>{ lower, res_root }; };
		layout.open_level_files = [] { return std::vector<std::string>{}; };
		return layout;
	}

	void write(std::string_view name, std::string_view content) const
	{
		std::ofstream out(res_root / std::string(name), std::ios::binary);
		out << content;
	}

	std::string text_of(std::string_view name) const
	{
		std::ifstream in(res_root / std::string(name), std::ios::binary);
		std::stringstream text;
		text << in.rdbuf();
		return text.str();
	}

	std::string queue_of_file(std::string_view name) const
	{
		const json::object file = json::parse(text_of(name)).as_object();
		const json::value* queue = file.if_contains("queue");
		return queue && queue->is_string() ? std::string(queue->as_string()) : std::string{};
	}

	edt::instance_material_site site() const { return { "", { CARD_ID }, { MESH_ID }, "mesh", std::string(outer.view()) }; }

	edt::instance_material_value open_value() { return edt::instance_material_of(edt::prefab_owner(*document), services, site()); }

	std::unique_ptr<edt::data_document> window(edt::instance_material_value&& opened)
	{
		auto data = std::make_unique<edt::data_document>(services, files());
		const edt::open_result result = data->open_embedded(std::move(opened.value));
		BOOST_REQUIRE_MESSAGE(result.opened, result.error);
		return data;
	}

	static bool set_queue(edt::data_document& data, std::string_view queue)
	{
		return data.edit([queue](json::value& shown) {
			shown.as_object()["queue"] = std::string(queue);
			return true;
		});
	}

	std::size_t records() const { return document->working()->get_root().children[0].overrides.size(); }

	test_util::temp_dir dir{ "edt_instance_material_prefab" };
	const fs::path res_root = dir.path() / "res";
	const fs::path lower = dir.path() / "engine";
	const res::tag outer = res::tag::make("cards/outer.prefab.desc");
	std::shared_ptr<scn::hot_reload_manager> hot;
	ecs::system_factory sf;
	std::shared_ptr<scn::context_manager> mgr;
	edt::editor_services services;
	std::unique_ptr<edt::prefab_document> document;
};

}

BOOST_FIXTURE_TEST_SUITE(EdtInstanceMaterialPrefab, prefab_host_fixture)

BOOST_AUTO_TEST_CASE(TheAnchor_OfAPrefabRecord_NamesThePrefab_AndALevelRecordKeepsItsForm)
{
	BOOST_TEST(edt::instance_material_anchor(site()) == "prefab:res:%2F%2Fcards%2Fouter.prefab.desc/node:c5/e1/mesh/material");
	BOOST_TEST(edt::instance_material_anchor({ "w0", { 0xc5 }, { 0xe1 }, "mesh" }) == "world:w0/node:c5/e1/mesh/material");
}

BOOST_AUTO_TEST_CASE(TheValue_IsOverThePrefabsMaterial_AndASaveWritesOneRecordAndOneStepOfThePrefabsHistory)
{
	const std::string material_file = text_of("cards/a.mat.desc");
	BOOST_REQUIRE(!material_file.empty());
	edt::instance_material_value opened = open_value();
	BOOST_REQUIRE_MESSAGE(opened.error.empty(), opened.error);
	BOOST_TEST(opened.value.value.at("__parent").as_string() == "res://cards/a.mat.desc");
	auto data = window(std::move(opened));
	BOOST_REQUIRE(!document->is_dirty());
	BOOST_REQUIRE(set_queue(*data, "mix"));

	const edt::save_result saved = data->save();

	BOOST_TEST(saved.saved, saved.error);
	BOOST_REQUIRE(records() == 1u);
	BOOST_TEST(document->working()->get_root().children[0].overrides[0].value.as_object().at("queue").as_string() == "mix");
	BOOST_TEST(document->is_dirty());
	BOOST_TEST(text_of("cards/a.mat.desc") == material_file, "the prefab's record changed, not the material file");

	BOOST_REQUIRE(document->undo());
	BOOST_TEST(records() == 0u);
	BOOST_TEST(text_of("cards/a.mat.desc") == material_file);
}

BOOST_AUTO_TEST_CASE(TheSink_RefusesARecordChangedElsewhere_ANodeThatIsGone_AndPlay)
{
	edt::instance_material_value opened = open_value();
	BOOST_REQUIRE(opened.error.empty());
	auto data = window(std::move(opened));
	BOOST_REQUIRE(set_queue(*data, "mix"));

	document->set_lock_source([] { return true; });
	BOOST_TEST(!data->save().saved);
	document->set_lock_source([] { return false; });

	BOOST_REQUIRE(document->edit([](scn::prefab_desc& prefab) {
		edt::override_edit::set_whole_value(prefab.get_root().children[0], std::span<const std::uint64_t>(&MESH_ID, 1), "mesh", "/material",
			json::value("res://cards/a.mat.desc"), 1);
		return true;
	}, "Set elsewhere"));
	BOOST_TEST(data->embedded_stale());
	BOOST_TEST(!data->save().saved);

	BOOST_REQUIRE(document->edit([](scn::prefab_desc& prefab) {
		prefab.get_root().children.clear();
		return true;
	}, "Remove the card"));
	BOOST_TEST(!data->save().saved);
	BOOST_TEST(!edt::instance_node_exists(edt::prefab_owner(*document), site()));
}

BOOST_AUTO_TEST_CASE(SaveToAsset_UnderAPrefab_WritesTheFile_ThenTheRecordGoesAsOneStepOfThePrefab)
{
	auto data = window(open_value());
	BOOST_REQUIRE(set_queue(*data, "transparent"));
	const edt::instance_material_save_ports ports{ edt::prefab_owner(*document), services, files() };

	const std::optional<std::string> why = edt::save_to_asset(ports, *data, site());

	BOOST_TEST(!why.has_value(), why.value_or(""));
	BOOST_TEST(queue_of_file("cards/a.mat.desc") == "transparent");
	BOOST_TEST(records() == 0u);
}

BOOST_AUTO_TEST_CASE(TheViewCache_OverAPrefab_ListsTheNestedInstancesChildren_AndFollowsTheDocumentsEdits)
{
	edt::override_edit::view_cache cache(services, edt::override_edit::prefab_view_source(*document));
	const prefab_node& card = document->working()->get_root().children[0];

	const auto first = cache.children(card, {});
	BOOST_REQUIRE(first);
	BOOST_REQUIRE(first->size() == 1u);
	BOOST_TEST((*first)[0].node.node_id == MESH_ID);
	BOOST_TEST(cache.children(card, {}).get() == first.get());

	BOOST_REQUIRE(document->edit([](scn::prefab_desc& prefab) {
		prefab.get_root().children[0].name = "Renamed";
		return true;
	}, "Rename the card"));

	const auto after = cache.children(document->working()->get_root().children[0], {});
	BOOST_TEST(after.get() != first.get());
	BOOST_TEST(cache.base(document->working()->get_root().children[0], std::span<const std::uint64_t>(&MESH_ID, 1))->has_value());
}

// #1403 PR 3c-2: the prefab editor's tree lists the children of a nested instance when the node instantiates a loaded prefab.
BOOST_AUTO_TEST_CASE(TheNestedInstance_IsAPrefabTheTreeUnfolds)
{
	BOOST_TEST(edt::override_edit::referenced_prefab(document->working()->get_root().children[0]) != nullptr);
	BOOST_TEST(edt::override_edit::referenced_prefab(document->working()->get_root()) == nullptr);
}

BOOST_AUTO_TEST_CASE(EditOfTheInspector_UnderAPrefab_OpensTheRecordOnTheNearestInstance)
{
	edt::inspector_target shown;
	shown.select_prefab(document->id(), { CARD_ID }, document->working_replaced(), { MESH_ID });
	std::string why;

	std::optional<edt::prefab_material_request> request = edt::prefab_material_request_of(shown, { MESH_ID }, "mesh", why);

	BOOST_REQUIRE_MESSAGE(request, why);
	BOOST_TEST(request->prefab == document->id());
	request->site.prefab = std::string(outer.view());
	BOOST_TEST(edt::instance_material_anchor(request->site) == edt::instance_material_anchor(site()));
	const edt::instance_material_value opened = edt::instance_material_of(edt::prefab_owner(*document), services, request->site);
	BOOST_TEST(opened.error.empty(), opened.error);
	BOOST_TEST(opened.value.value.at("__parent").as_string() == "res://cards/a.mat.desc");
}

BOOST_AUTO_TEST_CASE(EditOfTheInspector_UnderAPrefab_IsRefusedForAPrefabsOwnNode_AnotherTarget_AndTheLevel)
{
	edt::inspector_target shown;
	std::string why;
	BOOST_TEST(!edt::prefab_material_request_of(shown, { MESH_ID }, "mesh", why));
	BOOST_TEST(!why.empty());

	shown.select_prefab(document->id(), { CARD_ID }, document->working_replaced());
	why.clear();
	BOOST_TEST(!edt::prefab_material_request_of(shown, { MESH_ID }, "mesh", why));
	BOOST_TEST(!why.empty());

	shown.select_prefab(document->id(), { CARD_ID }, document->working_replaced(), { MESH_ID });
	why.clear();
	BOOST_TEST(!edt::prefab_material_request_of(shown, { 0x77 }, "mesh", why));
	BOOST_TEST(!why.empty());

	shown.reset();
	BOOST_TEST(shown.target().empty());
}

// #1403 PR 3c-2: a node of the nested instance picked in the prefab editor's tree. The Inspector edits it through override records on the
// instance node of the working copy (as in the level: transform, components, Reset to base), never the listed copy.
BOOST_AUTO_TEST_CASE(TheHandover_OfANestedInstancesNode_LendsThePrefabsCache_WritesRecordsIntoTheWorkingCopy_AndFollowsAnUndo)
{
	const std::string material_file = text_of("cards/a.mat.desc");
	BOOST_REQUIRE(!material_file.empty());
	edt::scene_document level;
	edt::inspector_panel inspector;
	const auto level_view = std::make_shared<edt::override_edit::view_cache>(services, level);
	inspector.set_view_cache(level_view);
	const auto prefab_view = std::make_shared<edt::override_edit::view_cache>(services, edt::override_edit::prefab_view_source(*document));
	edt::prefab_inspector_handover handover(inspector);
	const prefab_node& card = document->working()->get_root().children[0];
	const auto listed = prefab_view->children(card, {});
	BOOST_REQUIRE(listed && listed->size() == 1u);
	const prefab_node mesh = (*listed)[0].node;

	BOOST_REQUIRE(handover.select(*document, { CARD_ID }, { MESH_ID }, &mesh, prefab_view));

	BOOST_TEST(inspector.view_cache() == prefab_view);
	BOOST_TEST(inspector.is_readonly());
	BOOST_TEST(inspector.override_owner() == document->working_node({ CARD_ID }));
	BOOST_TEST(inspector.override_target() == std::vector<std::uint64_t>{ MESH_ID });
	BOOST_REQUIRE(inspector.selected_node() != nullptr);
	BOOST_TEST(inspector.selected_node()->node_id == MESH_ID);

	edt::override_edit::set_whole_value(*inspector.override_owner(), inspector.override_target(), "mesh", "/material",
		json::object{ { "__type", "material_desc" }, { "__parent", "res://cards/a.mat.desc" }, { "queue", "mix" } }, descs->current_version("material_desc"));
	BOOST_REQUIRE(edt::route_node_changed(handover.shown(), document.get(), level));

	BOOST_TEST(records() == 1u);
	BOOST_TEST(document->is_dirty());
	BOOST_TEST(text_of("cards/a.mat.desc") == material_file);
	BOOST_TEST(inspector.selected_node()->overrides.empty());
	BOOST_TEST(inspector.selected_node()->components.size() == mesh.components.size());

	BOOST_REQUIRE(document->undo());
	BOOST_TEST(records() == 0u);
	BOOST_REQUIRE(handover.follow(*document));
	BOOST_TEST(inspector.override_owner() == document->working_node({ CARD_ID }));
	BOOST_TEST(inspector.override_target() == std::vector<std::uint64_t>{ MESH_ID });
	BOOST_TEST(handover.shown().replaced() == document->working_replaced());

	// The node is taken out of the instance and an undo and a redo replace the working copy: nothing of it is left to show.
	scn::override_record removed;
	removed.target = { MESH_ID };
	removed.op = scn::override_op::remove;
	document->working_node({ CARD_ID })->overrides.push_back(removed);
	BOOST_REQUIRE(document->notify_edited("Remove"));
	BOOST_REQUIRE(document->undo());
	BOOST_TEST(handover.follow(*document));
	BOOST_REQUIRE(document->redo());
	BOOST_TEST(!handover.follow(*document));

	handover.release(true);
	BOOST_TEST(!handover.shown().is_prefab());
	BOOST_TEST(inspector.view_cache() == level_view);
	BOOST_TEST(inspector.selected_node() == nullptr);
	BOOST_TEST(inspector.override_owner() == nullptr);
}

BOOST_AUTO_TEST_CASE(TheHandover_OfAPrefabsOwnNode_LendsThePrefabsCacheToo_AndAMissingInstanceNodeIsRefused)
{
	edt::scene_document level;
	edt::inspector_panel inspector;
	const auto level_view = std::make_shared<edt::override_edit::view_cache>(services, level);
	inspector.set_view_cache(level_view);
	const auto prefab_view = std::make_shared<edt::override_edit::view_cache>(services, edt::override_edit::prefab_view_source(*document));
	edt::prefab_inspector_handover handover(inspector);

	BOOST_REQUIRE(handover.select(*document, { CARD_ID }, {}, nullptr, prefab_view));
	BOOST_TEST(inspector.view_cache() == prefab_view);
	BOOST_TEST(inspector.selected_node() == document->working_node({ CARD_ID }));
	BOOST_TEST(inspector.override_owner() == nullptr);

	const prefab_node listed;
	BOOST_TEST(!handover.select(*document, { 0x77 }, { MESH_ID }, &listed, prefab_view));
	handover.release(true);
	BOOST_TEST(inspector.view_cache() == level_view);
}

BOOST_AUTO_TEST_CASE(TheFollower_OverAPrefabOwner_KeepsTheWindow_AndRereadsItWhenThePrefabsRecordChanges)
{
	edt::scene_document level;
	edt::editor_events events;
	edt::document_manager documents(level, events);
	auto opened = window(open_value());
	const edt::document_id link = documents.open_instance(std::move(opened), level.id(), edt::instance_material_anchor(site()));
	BOOST_REQUIRE(link != 0);
	auto& data = static_cast<edt::data_document&>(*documents.find(link));
	BOOST_REQUIRE(set_queue(data, "mix"));
	BOOST_REQUIRE(data.save().saved);

	edt::follow_instance_material(documents, edt::prefab_owner(*document), site(), link, level.id());

	BOOST_TEST(documents.find(link) != nullptr);
	BOOST_TEST((documents.link_kind_of(link) == edt::link_kind::instance));
	BOOST_TEST(!data.is_dirty());
	BOOST_TEST(data.shown().at("queue").as_string() == "mix");

	BOOST_REQUIRE(document->edit([](scn::prefab_desc& prefab) {
		prefab.get_root().children[0].overrides.clear();
		return true;
	}, "Remove the record"));
	edt::follow_instance_material(documents, edt::prefab_owner(*document), site(), link, level.id());
	BOOST_TEST(documents.find(link) != nullptr);
	BOOST_TEST(data.shown().at("queue").as_string() != "mix");
	documents.shutdown();
}

BOOST_AUTO_TEST_CASE(AnOwnerOfAPrefabThatIsNotOpen_HasNoNode_IsLocked_AndRefusesAWrite_WithoutTouchingAnyDocument)
{
	edt::scene_document level;
	edt::editor_events events;
	edt::document_manager documents(level, events);
	const edt::instance_material_owner owner = edt::prefab_owner(documents, 4242);

	BOOST_TEST(owner.node(site()) == nullptr);
	BOOST_TEST(owner.locked());
	BOOST_TEST(owner.roots().empty());
	bool called = false;
	const std::string why = owner.write(site(), "x", [&called](scn::prefab_desc::prefab_node&) { called = true; });
	BOOST_TEST(!called);
	BOOST_TEST(why == "the prefab is closed");
	documents.shutdown();
}

BOOST_AUTO_TEST_CASE(ARevertOfThePrefab_MakesTheWindowStale_AReloadReadsItAgain_AndASaveWritesTheRecord)
{
	auto data = window(open_value());
	BOOST_REQUIRE(set_queue(*data, "mix"));
	BOOST_REQUIRE(data->save().saved);
	BOOST_REQUIRE(records() == 1u);

	BOOST_REQUIRE(document->revert().empty());
	BOOST_REQUIRE(records() == 0u);
	BOOST_TEST(data->embedded_stale());
	BOOST_REQUIRE(set_queue(*data, "other"));
	BOOST_TEST(!data->save().saved);

	BOOST_REQUIRE(data->reload().opened);
	BOOST_TEST(!data->embedded_stale());
	BOOST_REQUIRE(set_queue(*data, "transparent"));
	const edt::save_result saved = data->save();
	BOOST_TEST(saved.saved, saved.error);
	BOOST_REQUIRE(records() == 1u);
}

BOOST_AUTO_TEST_CASE(ACleanPrefabWithADirtyMaterialWindow_AsksBeforeClosing_AndSaveWritesTheWindowBeforeTheApply)
{
	edt::scene_document level;
	edt::editor_events events;
	edt::document_manager documents(level, events);
	const edt::document_id link = documents.open_instance(window(open_value()), level.id(), edt::instance_material_anchor(site()));
	BOOST_REQUIRE(link != 0);
	auto& data = static_cast<edt::data_document&>(*documents.find(link));
	BOOST_REQUIRE(!document->is_dirty());
	BOOST_TEST(!edt::close_asks(document->is_dirty(), edt::dirty_windows_under(documents, level.id())), "a clean window under a clean document: no question");

	BOOST_REQUIRE(set_queue(data, "mix"));
	const std::vector<edt::document_id> dirty = edt::dirty_windows_under(documents, level.id());
	BOOST_REQUIRE(dirty.size() == 1u);
	BOOST_TEST(dirty[0] == link);
	BOOST_TEST(edt::close_asks(document->is_dirty(), dirty));

	bool prefab_was_dirty_at_apply = false;
	int applies = 0;
	const edt::save_result saved = edt::save_windows_then_apply(documents, level.id(), [this] { return document->is_dirty(); }, [&] {
		++applies;
		prefab_was_dirty_at_apply = document->is_dirty();
		return document->save();
	});

	BOOST_TEST(saved.saved, saved.error);
	BOOST_TEST(!data.is_dirty());
	BOOST_TEST(applies == 1);
	BOOST_TEST(prefab_was_dirty_at_apply, "the window was written into the working copy before the apply");
	documents.shutdown();
}

BOOST_AUTO_TEST_CASE(AMaterialWindowThatCannotBeSaved_StopsTheApply_AndNamesTheWindow)
{
	edt::scene_document level;
	edt::editor_events events;
	edt::document_manager documents(level, events);
	const edt::document_id link = documents.open_instance(window(open_value()), level.id(), edt::instance_material_anchor(site()));
	auto& data = static_cast<edt::data_document&>(*documents.find(link));
	BOOST_REQUIRE(set_queue(data, "mix"));
	document->set_lock_source([] { return true; });
	int applies = 0;

	const edt::save_result saved = edt::save_windows_then_apply(documents, level.id(), [this] { return document->is_dirty(); }, [&] {
		++applies;
		return document->save();
	});

	BOOST_TEST(!saved.saved);
	BOOST_TEST(applies == 0);
	BOOST_TEST(saved.error.find("was not saved") != std::string::npos, saved.error);
	document->set_lock_source([] { return false; });
	documents.shutdown();
}

BOOST_AUTO_TEST_SUITE_END()

namespace {

// The prefab opened THROUGH the document manager (as the editor opens it), a clean level beside it: what links under a prefab meet in production.
struct managed_prefab_fixture : prefab_host_fixture
{
	managed_prefab_fixture()
	{
		document.reset();
		edt::asset_preview_desc preview;
		preview.id = "prefab";
		preview.suffix = ".prefab.desc";
		preview.multiple = true;
		preview.make_preview = [this](edt::editor_services&) -> std::unique_ptr<edt::previewable_document> {
			auto made = std::make_unique<edt::prefab_document>(services);
			made->set_files(files());
			return made;
		};
		kind = kinds.add_preview(std::move(preview));
		documents.set_preview_kinds(kinds, services, &problems);
		managed = dynamic_cast<edt::prefab_document*>(documents.open_preview(outer));
		BOOST_REQUIRE(managed != nullptr);
		BOOST_REQUIRE(managed->is_open());
	}

	~managed_prefab_fixture() { documents.shutdown(); }

	edt::instance_material_value managed_value() { return edt::instance_material_of(edt::prefab_owner(documents, managed->id()), services, site()); }

	edt::document_id open_link()
	{
		const edt::document_id link = documents.open_instance(window(managed_value()), managed->id(), edt::instance_material_anchor(site()));
		BOOST_REQUIRE(link != 0);
		return link;
	}

	// What a fresh read of the prefab's file says for the record of `site()`: the `queue` of the embedded value, empty when there is none.
	std::string recorded_queue_in_the_file()
	{
		edt::prefab_document reopened(services);
		reopened.set_files(files());
		reopened.open(outer);
		const edt::instance_material_value value = edt::instance_material_of(edt::prefab_owner(reopened), services, site());
		const json::value* queue = value.value.value.if_contains("queue");
		return queue && queue->is_string() ? std::string(queue->as_string()) : std::string{};
	}

	edt::data_document& data_of(edt::document_id link) { return static_cast<edt::data_document&>(*documents.find(link)); }

	edt::scene_document level;
	edt::editor_events events;
	edt::problem_list problems{ &events };
	edt::document_manager documents{ level, events };
	edt::asset_kind_registry kinds;
	edt::registration kind;
	edt::prefab_document* managed = nullptr;
};

}

BOOST_FIXTURE_TEST_SUITE(EdtInstanceMaterialManagedPrefab, managed_prefab_fixture)

BOOST_AUTO_TEST_CASE(AnOrphanOfAPrefabsNode_ReturnsToThatPrefab_WhenTheNodeIsBack)
{
	const edt::document_id link = open_link();
	auto& data = data_of(link);
	BOOST_REQUIRE(set_queue(data, "mix"));
	const edt::instance_material_owner owner = edt::prefab_owner(documents, managed->id());
	BOOST_REQUIRE(managed->edit([](scn::prefab_desc& prefab) {
		prefab.get_root().children.clear();
		return true;
	}, "Remove the card"));

	edt::follow_instance_material(documents, owner, site(), link, managed->id());
	BOOST_TEST((documents.link_kind_of(link) == edt::link_kind::orphan));

	BOOST_REQUIRE(managed->undo());
	edt::follow_instance_material(documents, owner, site(), link, managed->id());

	BOOST_TEST((documents.link_kind_of(link) == edt::link_kind::instance));
	BOOST_TEST(documents.link_parent(link) == managed->id());
	BOOST_TEST(data.is_dirty());
}

BOOST_AUTO_TEST_CASE(ADirtyWindow_StaysAsAnOrphan_WhenItsPrefabCloses_AndTouchesNothingFreed)
{
	const edt::document_id link = open_link();
	auto& data = data_of(link);
	BOOST_REQUIRE(set_queue(data, "mix"));

	// A preview that closes itself is swept at the next close or open (what the editor's window does when the person closes the tab).
	managed->close();
	documents.close(0);

	BOOST_REQUIRE(documents.find(link) != nullptr);
	BOOST_TEST((documents.link_kind_of(link) == edt::link_kind::orphan));
	BOOST_TEST(data.embedded_stale());
	BOOST_TEST(!data.save().saved);
	BOOST_TEST(!data.reload().opened);
	BOOST_TEST(data.is_dirty());
}

BOOST_AUTO_TEST_CASE(AnAgentIsToldWhyALinkUnderAPrefabIsNotItsToSave)
{
	const edt::document_id link = open_link();

	const std::optional<edt::save_refusal> refusal = edt::instance_save_refusal_of(level, documents, link);

	BOOST_REQUIRE(refusal.has_value());
	BOOST_TEST(refusal->why == edt::k_agent_under_prefab_text);
}

BOOST_AUTO_TEST_CASE(TheExitPath_SavesTheWindowsUnderAPrefabBeforeItAppliesIt_SoTheEditIsInTheFile)
{
	const edt::document_id link = open_link();
	BOOST_REQUIRE(set_queue(data_of(link), "mix"));
	BOOST_REQUIRE(!managed->is_dirty());
	bool prefab_dirty_when_applied = false;

	const edt::save_result saved = edt::save_prefabs_with_their_windows(documents, [this, &prefab_dirty_when_applied] {
		prefab_dirty_when_applied = managed->is_dirty();
		return managed->save().saved;
	});

	BOOST_TEST(saved.saved, saved.error);
	BOOST_TEST(prefab_dirty_when_applied, "the window was written into the working copy before the apply, which is then not empty-handed");
	BOOST_TEST(recorded_queue_in_the_file() == "mix");
}

BOOST_AUTO_TEST_CASE(TheExitPath_StopsAtAWindowThatRefuses_AndNamesIt_WithoutApplying)
{
	const edt::document_id link = open_link();
	BOOST_REQUIRE(set_queue(data_of(link), "mix"));
	managed->set_lock_source([] { return true; });
	bool applied = false;

	const edt::save_result saved = edt::save_prefabs_with_their_windows(documents, [&applied] { applied = true; return true; });

	BOOST_TEST(!saved.saved);
	BOOST_TEST(!applied);
	BOOST_TEST(saved.error.find("was not saved") != std::string::npos, saved.error);
	managed->set_lock_source([] { return false; });
}

BOOST_AUTO_TEST_CASE(SaveAll_OfACleanPrefabWithADirtyWindow_WritesTheWindow_ThenAppliesThePrefabInASecondPass)
{
	const edt::document_id link = open_link();
	BOOST_REQUIRE(set_queue(data_of(link), "mix"));
	BOOST_REQUIRE(!managed->is_dirty());
	edt::save_all_scene_ports ports;

	const edt::save_all_report report = edt::save_all_write(documents, ports);

	BOOST_TEST(report.failed.empty());
	BOOST_TEST(report.saved.size() == 2u, "the window and the prefab");
	BOOST_TEST(!data_of(link).is_dirty());
	BOOST_TEST(!managed->is_dirty());
	BOOST_TEST(recorded_queue_in_the_file() == "mix");
}

BOOST_AUTO_TEST_CASE(TheLimitRowOfAPrefab_HasItsOwnScope_AndDoesNotOfferSaveAsNew)
{
	edt::desc_problem_publisher publisher;
	std::size_t limit = 2;
	edt::instance_material_problem_source source(edt::instance_material_problem_source::ports{
		services, level, documents, problems, publisher, [&limit] { return limit; }, [this] { return files(); } });
	BOOST_REQUIRE(managed->edit([this](scn::prefab_desc& prefab) {
		for (std::uint64_t i = 0; i < 3; ++i) {
			scn::prefab_desc::prefab_node card = prefab.get_root().children[0];
			card.node_id = 0x100 + i;
			card.overrides.clear();
			json::object value = json::parse(std::format(R"({{ "__type": "material_desc", "__version": {}, "__parent": "res://cards/a.mat.desc", "queue": "q{}" }})",
				descs->current_version("material_desc"), i)).as_object();
			edt::override_edit::set_whole_value(card, std::span<const std::uint64_t>(&MESH_ID, 1), "mesh", "/material", json::value(value),
				descs->current_version("mesh_node_desc"));
			prefab.get_root().children.push_back(std::move(card));
		}
		return true;
	}, "Add cards"));

	source.tick();

	std::vector<edt::sourced_problem> rows;
	for (edt::sourced_problem& row : problems.list()) {
		if (row.source == "desc") rows.push_back(std::move(row));
	}
	BOOST_REQUIRE(rows.size() == 1u);
	BOOST_TEST(rows[0].item.message.find("3 different instance materials, more than the 2") != std::string::npos, rows[0].item.message);
	BOOST_TEST(rows[0].item.message.find("Save as new") == std::string::npos, rows[0].item.message);

	limit = 3;
	source.tick();
	BOOST_TEST(problems.size() == 0u);
}

BOOST_AUTO_TEST_SUITE_END()
