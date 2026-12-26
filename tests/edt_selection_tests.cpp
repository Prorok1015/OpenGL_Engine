#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "test_inspector_window.hpp"
#include "edt_inspector_panel.h"
#include "edt_scene_editor.h"
#include "edt_scene_hierarchy_panel.h"
#include "edt_selection_wiring.h"
#include "edt_ui_probe.h"
#include "edt_viewport_pick_apply.h"
#include "edt_scene_document.h"
#include "edt_world_controller.h"
#include <snk/editor/edt_editor_events.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/editor/edt_document_manager.h>
#include <snk/editor/edt_selection_service.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <map>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

// selection_service and the routing that replaced the hierarchy -> inspector/viewport callbacks.
// Not covered headless: the inspector's state (no accessors). The viewport is a std::function here; the real panel needs a gui_system.

namespace {

struct selection_fixture : test_util::scene_env
{
	selection_fixture()
	{
		state.world_descs.emplace_back();
		state.world_names.push_back("w");
		state.active_world_idx = 0;
		state.bind_events(&events);
		hierarchy.set_world_desc(&state.world_descs[0]);
		scn::node_index::get(reg); // before the first node_id_component
		service.set_registry_provider([this](const std::string& world) -> entt::registry* {
			return world == "w" ? &reg : nullptr;
		});
		connections = edt::wire_selection(events, service, state, editor, world_ctrl, hierarchy, inspector,
			[this](ecs::entity ent) {
				viewport.push_back(ent);
				order.push_back("viewport");
			});
	}

	entt::entity spawn(std::vector<uint64_t> path)
	{
		const auto ent = reg.create();
		reg.emplace<scn::node_id_component>(ent, scn::node_id_component{ std::move(path) });
		return ent;
	}

	static scn::prefab_desc::prefab_node node_of(uint64_t id, std::vector<scn::prefab_desc::prefab_node> children = {})
	{
		scn::prefab_desc::prefab_node node;
		node.name = "n" + std::to_string(id);
		node.node_id = id;
		node.children = std::move(children);
		return node;
	}

	std::vector<scn::prefab_desc::prefab_node>& nodes() { return state.world_descs[0].get_root().children; }

	// The world 1 { 10, 11 }, 2 with an empty history.
	void take_tree()
	{
		nodes() = { node_of(1, { node_of(10), node_of(11) }), node_of(2) };
		state.reset_history();
	}

	edt::selection at(std::vector<uint64_t> path)
	{
		edt::selection value;
		value.world = "w";
		value.path = std::move(path);
		return value;
	}

	edt::editor_events events;
	edt::selection_service service{ events };
	edt::editor_services services;
	edt::scene_document state;
	edt::scene_editor editor{ state, services };
	edt::world_controller world_ctrl{ state, services };
	edt::scene_hierarchy_panel hierarchy;
	edt::inspector_panel inspector;
	entt::registry reg;
	std::vector<ecs::entity> viewport;
	std::vector<std::string> order;
	std::vector<edt::connection> connections;
};

// The hierarchy drawn without a GPU and driven by a real mouse at the places its probe reports.
struct hierarchy_window_fixture : selection_fixture
{
	hierarchy_window_fixture()
	{
		hierarchy.set_ui_probe(std::make_shared<edt::ui_probe>([this](const std::string& line) {
			const std::size_t end = line.rfind('\'');
			const std::string item = line.substr(0, end + 1);
			ImVec2 at;
			std::istringstream state(line.substr(end + 1));
			std::string word;
			if (state >> word >> at.x >> at.y && word == "center") places[item] = at;
			else places.erase(item);
		}));
		hierarchy.set_on_delete_node([this](uint64_t id) { run([&] { editor.delete_entity(id); }); });
		hierarchy.set_on_delete_nodes([this](const std::vector<uint64_t>& ids) { run([&] { editor.delete_entities(ids); }); });
		hierarchy.set_on_duplicate_node([this](uint64_t id) { run([&] { editor.duplicate_entity(id); }); });
		hierarchy.set_on_duplicate_nodes([this](const std::vector<uint64_t>& ids) { run([&] { editor.duplicate_entities(ids); }); });
		hierarchy.set_on_reparent_node([this](uint64_t id, uint64_t parent, int place) {
			run([&] { editor.reparent_entity(id, parent, place); });
		});
		take_tree();
		frames(3);
		click("item hierarchy_toggle 'n1'", 0);
		BOOST_REQUIRE(places.contains("item hierarchy 'n10'"));
	}

	// While a row or its menu is drawn, a tree level is open or the menu's popup is the current window.
	template<class Edit>
	void run(Edit&& edit)
	{
		++edits;
		if (!(ImGui::GetCurrentWindow()->Flags & ImGuiWindowFlags_Popup) && ImGui::GetCurrentWindow()->DC.TreeDepth == 0) ++edits_after_the_tree;
		edit();
	}

	void frames(int count)
	{
		for (int i = 0; i < count; ++i) {
			imgui.frame([&] {
				ImGui::SetNextWindowPos(ImVec2(0.f, 0.f), ImGuiCond_Always);
				ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize, ImGuiCond_Always);
				hierarchy.render();
			});
		}
	}

	ImVec2 place(const std::string& item) const
	{
		const auto found = places.find(item);
		BOOST_REQUIRE_MESSAGE(found != places.end(), "not drawn: " << item);
		return found->second;
	}

	void move_to(const std::string& item)
	{
		const ImVec2 at = place(item);
		ImGui::GetIO().AddMousePosEvent(at.x, at.y);
		frames(2);
	}

	void click(const std::string& item, int button)
	{
		move_to(item);
		ImGui::GetIO().AddMouseButtonEvent(button, true);
		frames(2);
		ImGui::GetIO().AddMouseButtonEvent(button, false);
		frames(3);
	}

	void choose(const std::string& row, const std::string& entry)
	{
		click("item hierarchy '" + row + "'", 1);
		click("item hierarchy_menu '" + entry + "'", 0);
	}

	std::vector<uint64_t> ids_below(const scn::prefab_desc::prefab_node& node)
	{
		std::vector<uint64_t> ids;
		for (const auto& child : node.children) ids.push_back(child.node_id);
		return ids;
	}

	test_util::imgui_ctx imgui;
	std::map<std::string, ImVec2> places;
	int edits = 0;
	int edits_after_the_tree = 0;
};

}

BOOST_FIXTURE_TEST_SUITE(EdtSelectionTests, selection_fixture)

BOOST_AUTO_TEST_CASE(Service_SelectAndClearEmitWithThePayload)
{
	std::vector<edt::selection> seen;
	auto c = events.selection_changed.subscribe([&seen](const edt::selection& s) { seen.push_back(s); });

	auto value = at({ 4, 5 });
	value.target = { 5 };
	value.readonly = true;
	service.select(value);
	BOOST_REQUIRE(seen.size() == 1u);
	BOOST_TEST(seen[0].world == "w");
	BOOST_TEST((seen[0].path == std::vector<uint64_t>{ 4, 5 }));
	BOOST_TEST((seen[0].target == std::vector<uint64_t>{ 5 }));
	BOOST_TEST(seen[0].readonly);
	BOOST_TEST(service.has_selection());

	service.clear();
	BOOST_REQUIRE(seen.size() == 2u);
	BOOST_TEST(seen[1].empty());
	BOOST_TEST(!service.has_selection());
}

BOOST_AUTO_TEST_CASE(Service_ResetsOnActiveWorldChange)
{
	service.select(at({ 1 }));
	std::vector<bool> empty_when_seen;
	auto c = events.selection_changed.subscribe([&](const edt::selection& s) { empty_when_seen.push_back(s.empty()); });

	events.active_world_changed.emit(0);

	BOOST_TEST(!service.has_selection());
	BOOST_TEST((empty_when_seen == std::vector<bool>{ true }));
}

BOOST_AUTO_TEST_CASE(Service_FindsTheEntityByItsPath)
{
	const auto child = spawn({ 7, 8 });
	spawn({ 7 });

	service.select(at({ 7, 8 }));
	BOOST_CHECK(service.entity() == child);

	service.select(at({ 9 }));
	BOOST_CHECK(service.entity() == entt::null);

	auto other_world = at({ 7, 8 });
	other_world.world = "elsewhere";
	service.select(other_world);
	BOOST_CHECK(service.entity() == entt::null);

	service.select(at({ 7, 8 }));
	reg.destroy(child); // a push rebuilt the world: the path no longer leads anywhere
	BOOST_CHECK(service.entity() == entt::null);

	service.clear();
	BOOST_CHECK(service.entity() == entt::null);
}

BOOST_AUTO_TEST_CASE(Service_WithoutARegistryProviderHasNoEntity)
{
	edt::editor_events other_events;
	edt::selection_service bare(other_events);
	bare.select(at({ 1 }));
	BOOST_CHECK(bare.entity() == entt::null);
}

BOOST_AUTO_TEST_CASE(Edit_ClearsTheSelectionBeforeTheDescChanges_AndSelectsTheNodeAgainAfter)
{
	scn::prefab_desc::prefab_node node;
	node.name = "n";
	node.node_id = 11;
	state.world_descs[0].get_root().children.push_back(node);
	hierarchy.set_selected_node(&state.world_descs[0].get_root().children[0]);
	const auto ent = spawn({ 11 });
	service.select(at({ 11 }));
	BOOST_REQUIRE(hierarchy.get_selected_node());
	viewport.clear();
	std::vector<std::pair<bool, std::size_t>> seen; // empty, nodes in the world by then
	auto later = events.selection_changed.subscribe([&](const edt::selection& sel) { seen.emplace_back(sel.empty(), nodes().size()); });

	editor.create_entity("Empty"); // on_before_modify; no level is loaded, so the push itself bails out

	BOOST_TEST((seen == std::vector<std::pair<bool, std::size_t>>{ { true, 1u }, { false, 2u } }));
	BOOST_TEST(service.current().path == std::vector<uint64_t>{ 11 });
	BOOST_TEST(hierarchy.get_selected_node() == &nodes()[0]);
	BOOST_REQUIRE(viewport.size() == 2u);
	BOOST_CHECK(viewport[0] == entt::null);
	BOOST_CHECK(viewport[1] == ent);
}

BOOST_AUTO_TEST_CASE(Undo_ClearsTheSelectionBeforeTheDescChanges)
{
	state.reset_history();
	scn::prefab_desc::prefab_node node;
	node.name = "n";
	node.node_id = 11;
	state.world_descs[0].get_root().children.push_back(node);
	state.commit("Create entity");
	BOOST_REQUIRE(state.history().can_undo());
	hierarchy.set_selected_node(&state.world_descs[0].get_root().children[0]);
	service.select(at({ 11 }));
	BOOST_REQUIRE(hierarchy.get_selected_node());
	int cleared = 0;
	auto counting = events.selection_changed.subscribe([&cleared](const edt::selection& sel) {
		if (sel.empty()) ++cleared;
	});

	BOOST_REQUIRE(state.undo()); // the node the hierarchy points at goes

	BOOST_TEST(cleared == 1);
	BOOST_TEST(!service.has_selection());
	BOOST_TEST(hierarchy.get_selected_node() == nullptr);
	BOOST_TEST(state.world_descs[0].get_root().children.empty());
}

BOOST_AUTO_TEST_CASE(UndoAndRedo_KeepTheNodeThatStays)
{
	take_tree();
	editor.create_entity("Empty");
	BOOST_REQUIRE(hierarchy.select_path({ 1, 11 }, {}));

	BOOST_REQUIRE(state.undo());
	BOOST_TEST(nodes().size() == 2u);
	BOOST_TEST((service.current().path == std::vector<uint64_t>{ 1, 11 }));
	BOOST_TEST(hierarchy.get_selected_node() == &nodes()[0].children[1]);
	BOOST_TEST(inspector.selected_node() == &nodes()[0].children[1]);

	BOOST_REQUIRE(state.redo());
	BOOST_TEST(nodes().size() == 3u);
	BOOST_TEST((service.current().path == std::vector<uint64_t>{ 1, 11 }));
	BOOST_TEST(hierarchy.get_selected_node() == &nodes()[0].children[1]);
}

BOOST_AUTO_TEST_CASE(AMovedNode_StaysSelectedUnderItsNewParent_AndAfterTheUndo)
{
	take_tree();
	BOOST_REQUIRE(hierarchy.select_path({ 1, 10 }, {}));

	editor.reparent_entity(10, 2, -1);
	BOOST_TEST((service.current().path == std::vector<uint64_t>{ 2, 10 }));
	BOOST_TEST(hierarchy.get_selected_node() == &nodes()[1].children[0]);

	BOOST_REQUIRE(state.undo());
	BOOST_TEST((service.current().path == std::vector<uint64_t>{ 1, 10 }));

	hierarchy.select_paths({ { 1, 10 }, { 1, 11 } }, edt::pick_op::replace);
	editor.reparent_entity(1, 2, -1);
	BOOST_TEST((hierarchy.selected_node_ids() == std::vector<uint64_t>{ 10, 11 }));
	BOOST_TEST((service.current().path == std::vector<uint64_t>{ 2, 1, 11 }));
}

// Not its parent: the next Delete would remove a node nobody selected.
BOOST_AUTO_TEST_CASE(ANodeThatIsGone_LeavesNothingSelected_AndTheUndoDoesNotGuess)
{
	take_tree();
	BOOST_REQUIRE(hierarchy.select_path({ 1, 10 }, {}));

	editor.delete_entity(10);
	BOOST_TEST(!service.has_selection());
	BOOST_TEST(hierarchy.get_selected_node() == nullptr);

	BOOST_REQUIRE(state.undo());
	BOOST_TEST(!service.has_selection());

	BOOST_REQUIRE(hierarchy.select_path({ 1, 10 }, {}));
	editor.delete_entity(1);
	BOOST_TEST(!service.has_selection());
}

BOOST_AUTO_TEST_CASE(OfSeveralNodes_TheOnesThatStayAreSelected)
{
	take_tree();
	hierarchy.select_paths({ { 1, 10 }, { 2 }, { 1, 11 } }, edt::pick_op::replace);

	editor.create_entity("Empty");
	BOOST_TEST((hierarchy.selected_node_ids() == std::vector<uint64_t>{ 2, 10, 11 }));
	BOOST_TEST((service.current().path == std::vector<uint64_t>{ 1, 11 }));

	editor.delete_entity(11);
	BOOST_TEST((hierarchy.selected_node_ids() == std::vector<uint64_t>{ 2, 10 }));
	BOOST_TEST((service.current().path == std::vector<uint64_t>{ 2 })); // the last one left takes the Inspector

	editor.delete_entity(2);
	BOOST_TEST((hierarchy.selected_node_ids() == std::vector<uint64_t>{ 10 }));
	BOOST_TEST((service.current().path == std::vector<uint64_t>{ 1, 10 }));

	editor.delete_entities({ 10 });
	BOOST_TEST(hierarchy.selected_node_ids().empty());
}

BOOST_AUTO_TEST_CASE(ASelectionMadeOrDroppedByAPerson_IsNotBroughtBackByALaterEdit)
{
	take_tree();
	BOOST_REQUIRE(hierarchy.select_path({ 1, 10 }, {}));
	service.clear();
	editor.create_entity("Empty");
	BOOST_TEST(!service.has_selection());

	BOOST_REQUIRE(hierarchy.select_path({ 2 }, {}));
	editor.create_entity("Empty");
	BOOST_TEST((service.current().path == std::vector<uint64_t>{ 2 }));
}

// An edit that threw between about_to_change() and commit().
BOOST_AUTO_TEST_CASE(AChangeWithoutACommit_DoesNotOverrideWhatThePersonDidSince)
{
	take_tree();
	BOOST_REQUIRE(hierarchy.select_path({ 1, 10 }, {}));
	state.about_to_change();
	service.clear();
	state.commit("Another edit");
	BOOST_TEST(!service.has_selection());

	BOOST_REQUIRE(hierarchy.select_path({ 1, 10 }, {}));
	state.about_to_change();
	BOOST_REQUIRE(hierarchy.select_path({ 2 }, {}));
	service.clear();
	editor.create_entity("Empty");
	BOOST_TEST(!service.has_selection());
}

BOOST_AUTO_TEST_CASE(ACommitMadeByAListenerOfTheClear_RestoresNothingBeforeTheNodesMove)
{
	take_tree();
	BOOST_REQUIRE(hierarchy.select_path({ 1, 11 }, {}));
	bool nested = false;
	bool empty_after_nested = false;
	auto committing = events.selection_changed.subscribe([&](const edt::selection& sel) {
		if (!sel.empty() || nested) return;
		nested = true;
		nodes()[1].name = "typed";
		state.commit("Edit node");
		empty_after_nested = !service.has_selection();
	});

	editor.delete_entity(10);

	BOOST_TEST(nested);
	BOOST_TEST(empty_after_nested);
	BOOST_TEST((service.current().path == std::vector<uint64_t>{ 1, 11 }));
	BOOST_TEST(hierarchy.get_selected_node() == &nodes()[0].children[0]);
}

BOOST_AUTO_TEST_CASE(Push_FindsTheRespawnedEntityAfterTheListenersOfDocumentChanged)
{
	auto old_ent = spawn({ 3 });
	service.select(at({ 3 }));
	viewport.clear();
	order.clear();
	reg.destroy(old_ent);
	const auto new_ent = spawn({ 3 }); // the world was rebuilt by the push

	std::vector<uint64_t> generations;
	auto later = events.document_changed.subscribe([&](edt::document_id, uint64_t generation) {
		generations.push_back(generation);
		order.push_back("later");
	});
	state.touch_descs();
	state.notify_changed();

	BOOST_REQUIRE(viewport.size() == 1u);
	BOOST_CHECK(viewport[0] == new_ent);
	BOOST_TEST((order == std::vector<std::string>{ "viewport", "later" }));
	BOOST_TEST((generations == std::vector<uint64_t>{ state.desc_generation }));
	BOOST_TEST(service.has_selection()); // a push alone does not drop the selection
}

BOOST_AUTO_TEST_CASE(Push_WithoutASelectionClearsTheViewportEntity)
{
	state.notify_changed();
	BOOST_REQUIRE(viewport.size() == 1u);
	BOOST_CHECK(viewport[0] == entt::null);
}

BOOST_AUTO_TEST_CASE(WorldSwitch_ClearsTheSelectionOnceAndBeforeLaterListeners)
{
	scn::prefab_desc::prefab_node node;
	node.node_id = 2;
	state.world_descs[0].get_root().children.push_back(node);
	hierarchy.set_selected_node(&state.world_descs[0].get_root().children[0]);
	spawn({ 2 });
	service.select(at({ 2 }));
	viewport.clear();
	order.clear();

	bool selection_was_empty = false;
	auto later = events.active_world_changed.subscribe([&](edt::document_id) {
		selection_was_empty = !service.has_selection();
		order.push_back("later");
	});
	world_ctrl.on_world_switched(0);

	BOOST_TEST(selection_was_empty);
	BOOST_TEST(hierarchy.get_selected_node() == nullptr);
	BOOST_TEST((order == std::vector<std::string>{ "viewport", "later" }));
	BOOST_REQUIRE(viewport.size() == 1u);
	BOOST_CHECK(viewport[0] == entt::null);
}

BOOST_AUTO_TEST_CASE(Service_ReentrantClearDoesNotChangeThePayloadLaterSlotsRead)
{
	bool cleared = false;
	auto first = events.selection_changed.subscribe([&](const edt::selection&) {
		if (!cleared) {
			cleared = true;
			service.clear();
		}
	});
	std::vector<std::vector<uint64_t>> seen;
	auto second = events.selection_changed.subscribe([&](const edt::selection& s) { seen.push_back(s.path); });

	service.select(at({ 7, 8 }));

	// The nested clear reaches the second slot first; the select that started it still announces its own value.
	BOOST_REQUIRE(seen.size() == 2u);
	BOOST_TEST(seen[0].empty());
	BOOST_TEST((seen[1] == std::vector<uint64_t>{ 7, 8 }));
	BOOST_TEST(!service.has_selection());
}

BOOST_AUTO_TEST_CASE(Connections_StopRoutingWhenDropped)
{
	connections.clear();
	service.select(at({ 1 }));
	state.notify_changed();
	BOOST_TEST(viewport.empty());
}

BOOST_AUTO_TEST_CASE(SelectPaths_ReplaceAddRemove_FollowTheViewportBoxRules)
{
	const auto add_node = [](std::vector<scn::prefab_desc::prefab_node>& into, std::uint64_t id) -> scn::prefab_desc::prefab_node& {
		scn::prefab_desc::prefab_node node;
		node.node_id = id;
		node.name = "n" + std::to_string(id);
		into.push_back(node);
		return into.back();
	};
	auto& children = state.world_descs[0].get_root().children;
	children.reserve(4);
	add_node(children, 1);
	add_node(children, 2);
	add_node(children, 3);
	add_node(children[1].children, 20);
	using paths = std::vector<std::vector<uint64_t>>;
	const auto ids = [this] { return hierarchy.selected_node_ids(); };

	hierarchy.select_paths(paths{ { 1 } }, edt::pick_op::replace);
	BOOST_TEST((ids() == std::vector<uint64_t>{ 1 }));
	BOOST_TEST(service.current().path == std::vector<uint64_t>{ 1 });

	hierarchy.select_paths(paths{ { 2 }, { 3 } }, edt::pick_op::add);
	BOOST_TEST((ids() == std::vector<uint64_t>{ 1, 2, 3 }));
	BOOST_TEST(hierarchy.get_selected_node()->node_id == 3u);

	hierarchy.select_paths(paths{ { 2 } }, edt::pick_op::remove);
	BOOST_TEST((ids() == std::vector<uint64_t>{ 1, 3 }));

	int announced = 0;
	auto count = events.selection_changed.subscribe([&announced](const edt::selection&) { ++announced; });
	hierarchy.select_paths(paths{ { 2 } }, edt::pick_op::remove);
	hierarchy.select_paths(paths{}, edt::pick_op::add);
	BOOST_TEST(announced == 0);

	hierarchy.select_paths(paths{ { 3 } }, edt::pick_op::remove);
	BOOST_TEST((ids() == std::vector<uint64_t>{ 1 }));
	hierarchy.select_paths(paths{ { 1 } }, edt::pick_op::remove);
	BOOST_TEST(ids().empty());
	BOOST_TEST(service.current().empty());

	hierarchy.select_paths(paths{ { 1 }, { 2 } }, edt::pick_op::replace);
	BOOST_TEST((ids() == std::vector<uint64_t>{ 1, 2 }));
	hierarchy.select_paths(paths{}, edt::pick_op::replace);
	BOOST_TEST(ids().empty());
	BOOST_TEST(service.current().empty());
}

BOOST_AUTO_TEST_CASE(SelectPaths_OnlyAnInstanceOwnerTakesTheTailOfAPath_APlainNodeWithAnUnknownChildSkipsIt)
{
	auto& children = state.world_descs[0].get_root().children;
	children.reserve(3);
	scn::prefab_desc::prefab_node plain;
	plain.node_id = 5;
	plain.name = "plain";
	children.push_back(plain);
	scn::prefab_desc::prefab_node instance;
	instance.node_id = 6;
	instance.name = "instance";
	scn::prefab_desc::prefab_comp_node reference;
	reference.type_name = "prefab_desc";
	reference.parent_desc = rs->require<desc::desc_base>(res::tag{ "memory://t/gone_parent.prefab.desc" });
	instance.components["prefab"] = reference;
	children.push_back(instance);
	using paths = std::vector<std::vector<uint64_t>>;

	hierarchy.select_paths(paths{ { 5, 77, 78 }, { 99 }, { 6, 77, 78 } }, edt::pick_op::replace);
	BOOST_TEST((hierarchy.selected_node_ids() == std::vector<uint64_t>{ 6 }));
	hierarchy.select_paths(paths{ { 5, 77 } }, edt::pick_op::replace);
	BOOST_TEST(hierarchy.selected_node_ids().empty());
}

BOOST_AUTO_TEST_CASE(SelectPaths_TheSameSetWithTheSamePrimary_AnnouncesNothing)
{
	auto& children = state.world_descs[0].get_root().children;
	children.reserve(3);
	for (const std::uint64_t id : { 1, 2 }) {
		scn::prefab_desc::prefab_node node;
		node.node_id = id;
		children.push_back(node);
	}
	using paths = std::vector<std::vector<uint64_t>>;
	hierarchy.select_paths(paths{ { 1 }, { 2 } }, edt::pick_op::replace);
	int announced = 0;
	auto count = events.selection_changed.subscribe([&announced](const edt::selection&) { ++announced; });
	hierarchy.select_paths(paths{ { 1 }, { 2 } }, edt::pick_op::replace);
	BOOST_TEST(announced == 0);
	hierarchy.select_paths(paths{ { 2 }, { 1 } }, edt::pick_op::replace);
	BOOST_TEST(announced == 1);
}

BOOST_AUTO_TEST_CASE(ApplyViewportPick_BoxSingleClickAndEmptySpace_TakeTheirOwnBranches)
{
	auto& children = state.world_descs[0].get_root().children;
	children.reserve(4);
	for (const std::uint64_t id : { 1, 2, 3 }) {
		scn::prefab_desc::prefab_node node;
		node.node_id = id;
		children.push_back(node);
	}
	const auto ids = [this] { return hierarchy.selected_node_ids(); };
	using paths = std::vector<std::vector<uint64_t>>;

	edt::apply_viewport_pick(hierarchy, service, { paths{ { 1 }, { 2 } }, edt::pick_op::replace, true });
	BOOST_TEST((ids() == std::vector<uint64_t>{ 1, 2 }));

	edt::apply_viewport_pick(hierarchy, service, { paths{ { 3 } }, edt::pick_op::add, false });
	BOOST_TEST((ids() == std::vector<uint64_t>{ 1, 2, 3 }));

	edt::apply_viewport_pick(hierarchy, service, { paths{}, edt::pick_op::add, false });
	edt::apply_viewport_pick(hierarchy, service, { paths{}, edt::pick_op::remove, false });
	BOOST_TEST((ids() == std::vector<uint64_t>{ 1, 2, 3 }));

	edt::apply_viewport_pick(hierarchy, service, { paths{ { 2 } }, edt::pick_op::replace, false });
	BOOST_TEST((ids() == std::vector<uint64_t>{ 2 }));

	edt::apply_viewport_pick(hierarchy, service, { paths{}, edt::pick_op::replace, false });
	BOOST_TEST(service.current().empty());

	edt::apply_viewport_pick(hierarchy, service, { paths{ { 1 } }, edt::pick_op::replace, false });
	edt::apply_viewport_pick(hierarchy, service, { paths{}, edt::pick_op::replace, true });
	BOOST_TEST(service.current().empty());
}

// The menu of a row is drawn inside the loop over its siblings, the edit changes that very vector.
BOOST_FIXTURE_TEST_CASE(DeleteAndDuplicateOfAChildFromItsMenu_RunAfterTheTreeIsDrawn, hierarchy_window_fixture)
{
	choose("n10", "Duplicate");
	BOOST_REQUIRE_EQUAL(nodes()[0].children.size(), 3u);
	BOOST_TEST(nodes()[0].children[0].node_id == 10u);
	BOOST_TEST(nodes()[0].children[2].node_id == 11u);

	choose("n11", "Delete");
	BOOST_REQUIRE_EQUAL(nodes()[0].children.size(), 2u);
	choose("n10", "Delete");
	BOOST_REQUIRE_EQUAL(nodes()[0].children.size(), 1u);
	BOOST_TEST(edits == 3);
	BOOST_TEST(edits_after_the_tree == 3);
}

// #1931: the rename began while the tree was drawn and was dropped at the end of the same frame.
BOOST_FIXTURE_TEST_CASE(RenameFromTheMenuOrByADoubleClick_OpensAField_AndEnterTakesTheName, hierarchy_window_fixture)
{
	std::vector<std::pair<std::string, std::string>> renames;
	hierarchy.set_on_rename_node([&renames](const std::string& from, const std::string& to) { renames.emplace_back(from, to); });
	const auto press = [this](ImGuiKey key) {
		ImGui::GetIO().AddKeyEvent(key, true);
		frames(1);
		ImGui::GetIO().AddKeyEvent(key, false);
		frames(2);
	};
	// In two parts: the field must not select its text again between them.
	const auto type = [this](const char* first, const char* second) {
		ImGui::GetIO().AddInputCharactersUTF8(first);
		frames(2);
		ImGui::GetIO().AddInputCharactersUTF8(second);
		frames(2);
	};

	choose("n10", "Rename");
	BOOST_REQUIRE(hierarchy.renaming() == 10u);
	type("la", "mp");
	press(ImGuiKey_Enter);
	BOOST_TEST(hierarchy.renaming() == 0u);
	BOOST_TEST(nodes()[0].children[0].name == "lamp");

	move_to("item hierarchy 'n11'");
	for (const bool down : { true, false, true, false }) {
		ImGui::GetIO().AddMouseButtonEvent(0, down);
		frames(2);
	}
	BOOST_REQUIRE(hierarchy.renaming() == 11u);
	type("do", "or");
	press(ImGuiKey_Enter);
	BOOST_TEST(nodes()[0].children[1].name == "door");
	BOOST_REQUIRE(renames.size() == 2u);
	BOOST_TEST(renames[0].first == "n10");
	BOOST_TEST(renames[1].second == "door");

	choose("lamp", "Rename");
	BOOST_REQUIRE(hierarchy.renaming() == 10u);
	type("no", "pe");
	press(ImGuiKey_Escape);
	BOOST_TEST(hierarchy.renaming() == 0u);
	BOOST_TEST(nodes()[0].children[0].name == "lamp");
}

BOOST_FIXTURE_TEST_CASE(DeleteSelectionFromAChildsMenu_TakesItsParentToo, hierarchy_window_fixture)
{
	hierarchy.select_paths({ { 1 }, { 1, 10 }, { 1, 11 } }, edt::pick_op::replace);
	choose("n10", "Duplicate Selection");
	BOOST_TEST(nodes().size() == 3u);
	BOOST_TEST(nodes()[0].children.size() == 4u);
	BOOST_TEST((hierarchy.selected_node_ids() == std::vector<uint64_t>{ 1, 10, 11 }));

	choose("n10", "Delete Selection");
	BOOST_TEST(nodes().size() == 2u);
	BOOST_TEST(hierarchy.selected_node_ids().empty());
	BOOST_TEST(edits == 2);
	BOOST_TEST(edits_after_the_tree == 2);
}

BOOST_FIXTURE_TEST_CASE(ADragOfAChildOntoAnotherRow_MovesItAfterTheTreeIsDrawn, hierarchy_window_fixture)
{
	move_to("item hierarchy 'n10'");
	ImGui::GetIO().AddMouseButtonEvent(0, true);
	frames(2);
	move_to("item hierarchy 'n2'");
	ImGui::GetIO().AddMouseButtonEvent(0, false);
	frames(3);
	BOOST_TEST((ids_below(nodes()[0]) == std::vector<uint64_t>{ 11 }));
	BOOST_TEST((ids_below(nodes()[1]) == std::vector<uint64_t>{ 10 }));
	BOOST_TEST(edits == 1);
	BOOST_TEST(edits_after_the_tree == 1);
}

// Whoever acts on the selected node of the level compares its document with the level's.
BOOST_FIXTURE_TEST_CASE(ARowOfTheHierarchy_SelectsInTheLevelDocument, hierarchy_window_fixture)
{
	edt::document_manager documents{ state, events };
	BOOST_REQUIRE(documents.scene().id() != 0u);
	click("item hierarchy 'n10'", 0);
	BOOST_REQUIRE(service.has_selection());
	BOOST_TEST(service.current().document == documents.scene().id());
}

BOOST_AUTO_TEST_SUITE_END()
