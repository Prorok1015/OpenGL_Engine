#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "edt_override_edit.h"
#include "edt_scene_document.h"
#include "edt_scene_editor.h"
#include "edt_ui_elements.h"
#include "edt_viewport_ui_drag.h"
#include <snk/editor/edt_editor_services.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_text.h>
#include <snk/scene/ui/scn_ui_grid.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <glm/gtc/matrix_transform.hpp>
#include <entt/entt.hpp>
#include <cstdint>
#include <string>
#include <vector>

// #1768: UI elements in the Scene view: picking over ui_rect and moving their ui_anchor offsets.

namespace {

namespace json = boost::json;

struct ui_world
{
	ui_world()
	{
		root = registry.create();
		registry.emplace<scn::world_root_component>(root);
	}

	entt::entity node(entt::entity parent, std::uint64_t id, glm::vec2 min, glm::vec2 max, std::string name = "element")
	{
		const entt::entity entity = registry.create();
		registry.emplace<scn::parent_component>(entity, parent);
		registry.get_or_emplace<scn::children_component>(parent).children.push_back(entity);
		registry.emplace<scn::name_component>(entity, scn::name_component{ std::move(name) });
		if (id != 0) {
			registry.emplace<scn::node_id_component>(entity, scn::node_id_component{ { id } });
		}
		registry.emplace<scn::ui_anchor>(entity, scn::ui_anchor{ .offset_min = min, .offset_max = max });
		registry.emplace<scn::ui_rect>(entity, scn::ui_rect{ min, max });
		return entity;
	}

	entt::entity image(entt::entity parent, std::uint64_t id, glm::vec2 min, glm::vec2 max)
	{
		const entt::entity entity = node(parent, id, min, max);
		registry.emplace<scn::ui_image>(entity);
		return entity;
	}

	// One pixel of the 1000 x 1000 image is one UI unit.
	static edt::pick_point at(glm::vec2 pixel)
	{
		edt::pick_point point;
		point.view = glm::translate(glm::mat4{ 1.f }, glm::vec3{ 0.f, 0.f, -10.f });
		point.projection = glm::ortho(0.f, 1000.f, -1000.f, 0.f, 0.1f, 100.f);
		point.pixel = pixel;
		point.image_size = { 1000.f, 1000.f };
		return point;
	}

	static edt::pick_box box(glm::vec2 a, glm::vec2 b)
	{
		const edt::pick_point camera = at({ 0.f, 0.f });
		return { camera.view, camera.projection, a, b, camera.image_size };
	}

	std::uint64_t picked(glm::vec2 pixel)
	{
		const auto found = edt::pick_ui_element(registry, at(pixel));
		return found ? found->node.path.back() : 0;
	}

	std::vector<std::uint64_t> boxed(glm::vec2 a, glm::vec2 b)
	{
		const edt::box_elements found = edt::pick_ui_elements_in_box(registry, box(a, b));
		std::vector<std::uint64_t> out;
		for (const edt::picked_node& node : found.drawn.empty() ? found.containers : found.drawn) out.push_back(node.path.back());
		std::ranges::sort(out);
		return out;
	}

	entt::registry registry;
	entt::entity root;
};

struct drag_world : ui_world
{
	drag_world()
	{
		panel = node(root, 1, { 10.f, 20.f }, { 110.f, 120.f });
	}

	void press(edt::ui_drag_axis axis = edt::ui_drag_axis::both)
	{
		const std::vector<entt::entity> selected{ panel };
		drag.begin(registry, selected, panel, axis, { 50.f, 50.f });
		BOOST_REQUIRE(drag.active());
	}

	// Updates the drag; what it was told to write is `written`.
	void update(const edt::ui_drag_frame& at)
	{
		drag.update(at, [this](std::span<const edt::moved_element> moved) {
			written.insert(written.end(), moved.begin(), moved.end());
			return writes;
		});
	}

	edt::ui_drag_frame frame(glm::vec2 point, bool button_down = true)
	{
		return { .world = &registry, .primary = panel, .button_down = button_down, .point = point };
	}

	glm::vec2 offset() const { return registry.get<scn::ui_anchor>(panel).offset_min; }

	entt::entity panel = entt::null;
	edt::viewport_ui_drag drag;
	std::vector<edt::moved_element> written;
	bool writes = true;
};

constexpr const char* BUTTON = R"({
	"__type": "prefab_desc", "__version": 5,
	"components": { "a": { "__type": "ui_anchor_desc", "offset_max": [10, 10] } },
	"children": [
		{ "__id": "00000000000000c1", "name": "label",
		  "components": { "a": { "__type": "ui_anchor_desc", "offset_min": [1, 1], "offset_max": [5, 5] } } }
	]
})";

constexpr const char* HUD = R"({
	"__type": "world_desc", "__version": 5, "name": "hud", "systems": [],
	"children": [
		{ "__id": "00000000000000a5", "name": "Panel",
		  "components": { "a": { "__type": "ui_anchor_desc", "max": [1, 1], "offset_max": [100, 50] } } },
		{ "__id": "00000000000000e1", "name": "Ok",
		  "components": { "inst": { "__type": "prefab_desc", "__parent": "memory://t/button.prefab.desc" } } }
	]
})";

struct move_fixture : test_util::scene_env
{
	move_fixture()
	{
		put("button.prefab.desc", BUTTON);
		const auto world = load<scn::world_desc>(put("hud.desc", HUD));
		BOOST_REQUIRE(world);
		scene.world_descs.push_back(*world);
		scene.world_names.emplace_back("hud");
		scene.world_tags.push_back(world->get_tag());
		scene.active_world_idx = 0;
		services.base_descs = descs.get();
		services.base_resources = rs.get();
		services.base_assembler = assembler.get();
		editor.emplace(scene, services);
		scene.set_pusher([] { return true; });
		scene.set_world_reloader([](std::size_t) { return true; });
		scene.set_node_patcher(nullptr);
		scene.reset_history();
		scene.mark_clean();
	}

	const scn::prefab_desc::prefab_node& child(std::size_t index)
	{
		return scene.world_descs[0].get_root().children[index];
	}

	json::object instance_anchor(std::vector<std::uint64_t> target)
	{
		const auto base = edt::override_edit::find_base_node(*assembler, child(1), target, res::tag{});
		BOOST_REQUIRE(base.has_value());
		return edt::override_edit::effective_component(child(1), target, "a",
			edt::override_edit::component_json(base->components.at("a")));
	}

	static glm::vec2 vec(const json::object& object, const char* field)
	{
		const json::array& values = object.at(field).as_array();
		return { values[0].to_number<float>(), values[1].to_number<float>() };
	}

	edt::editor_services services;
	edt::scene_document scene;
	std::optional<edt::scene_editor> editor;
};

}

BOOST_AUTO_TEST_SUITE(EdtUiElements)

BOOST_FIXTURE_TEST_CASE(OfOverlappingElements_TheLaterInTreeOrderWins, ui_world)
{
	const auto back = image(root, 1, { 0.f, 0.f }, { 100.f, 100.f });
	image(back, 2, { 10.f, 10.f }, { 60.f, 60.f });
	image(root, 3, { 40.f, 40.f }, { 90.f, 90.f });

	BOOST_TEST(picked({ 5.f, 5.f }) == 1u);
	BOOST_TEST(picked({ 20.f, 20.f }) == 2u);
	BOOST_TEST(picked({ 50.f, 50.f }) == 3u);
	BOOST_TEST(picked({ 200.f, 200.f }) == 0u);
}

BOOST_FIXTURE_TEST_CASE(AnEmptyContainer_DoesNotTakeTheClickFromAPicture, ui_world)
{
	image(root, 1, { 0.f, 0.f }, { 100.f, 100.f });
	node(root, 2, { 0.f, 0.f }, { 200.f, 200.f });

	BOOST_TEST(picked({ 50.f, 50.f }) == 1u);
	BOOST_TEST(picked({ 150.f, 150.f }) == 2u);
}

BOOST_FIXTURE_TEST_CASE(AClipCutsWhatIsPicked, ui_world)
{
	const auto cut = image(root, 1, { 0.f, 0.f }, { 100.f, 100.f });
	registry.emplace<scn::ui_clip_rect>(cut, scn::ui_clip_rect{ { 0.f, 0.f }, { 40.f, 100.f } });
	const auto gone = image(root, 2, { 200.f, 0.f }, { 300.f, 100.f });
	registry.emplace<scn::ui_clip_rect>(gone, scn::ui_clip_rect{ { 200.f, 0.f }, { 200.f, 100.f } });

	BOOST_TEST(picked({ 20.f, 20.f }) == 1u);
	BOOST_TEST(picked({ 70.f, 20.f }) == 0u);
	BOOST_TEST(picked({ 250.f, 20.f }) == 0u);
	BOOST_TEST(!edt::ui_element_outline(registry, gone).has_value());
}

BOOST_FIXTURE_TEST_CASE(AHiddenElement_IsSeenThrough, ui_world)
{
	image(root, 1, { 0.f, 0.f }, { 100.f, 100.f });
	const auto front = image(root, 2, { 0.f, 0.f }, { 100.f, 100.f });
	registry.emplace<scn::hidden_component>(front);

	BOOST_TEST(picked({ 50.f, 50.f }) == 1u);
}

BOOST_FIXTURE_TEST_CASE(AnElementWithoutAnId_BelongsToTheNodeAbove, ui_world)
{
	const auto owner = node(root, 1, { 0.f, 0.f }, { 100.f, 100.f });
	image(owner, 0, { 0.f, 0.f }, { 10.f, 10.f });

	BOOST_TEST(picked({ 5.f, 5.f }) == 1u);
}

BOOST_AUTO_TEST_CASE(ARayThatDoesNotMeetThePlane_HasNoUiPoint)
{
	const auto hit = edt::ui_point_of({ 30.f, -40.f, 5.f }, { 0.f, 0.f, -1.f });
	BOOST_REQUIRE(hit.has_value());
	BOOST_TEST(hit->x == 30.f);
	BOOST_TEST(hit->y == 40.f);
	BOOST_TEST(!edt::ui_point_of({ 0.f, 0.f, 5.f }, { 1.f, 0.f, 0.f }).has_value());
	BOOST_TEST(!edt::ui_point_of({ 0.f, 0.f, 5.f }, { 0.f, 0.f, 1.f }).has_value());
}

BOOST_FIXTURE_TEST_CASE(ABox_TakesWhatTouchesIt_ContainersOnlyWithoutPictures, ui_world)
{
	const auto panel = node(root, 1, { 0.f, 0.f }, { 500.f, 500.f });
	image(panel, 2, { 10.f, 10.f }, { 50.f, 50.f });
	const auto cut = image(panel, 3, { 100.f, 10.f }, { 200.f, 50.f });
	registry.emplace<scn::ui_clip_rect>(cut, scn::ui_clip_rect{ { 100.f, 10.f }, { 120.f, 50.f } });

	BOOST_TEST(boxed({ 40.f, 40.f }, { 110.f, 45.f }) == (std::vector<std::uint64_t>{ 2, 3 }), boost::test_tools::per_element());
	BOOST_TEST(boxed({ 150.f, 20.f }, { 160.f, 30.f }) == (std::vector<std::uint64_t>{ 1 }), boost::test_tools::per_element());
	BOOST_TEST(boxed({ 600.f, 600.f }, { 700.f, 700.f }).empty());
}

BOOST_FIXTURE_TEST_CASE(TheGizmo_DoesNotMoveARowOfAGrid_ButMovesWhatTheFilePutsInIt, ui_world)
{
	const auto grid = node(root, 1, { 0.f, 0.f }, { 100.f, 100.f }, "cards");
	registry.emplace<scn::ui_grid>(grid);
	const auto header = node(grid, 2, { 0.f, 0.f }, { 10.f, 10.f });
	const auto row = node(grid, 0, { 0.f, 0.f }, { 10.f, 10.f });
	registry.emplace<scn::ui_item>(row);
	const auto in_row = node(row, 3, { 0.f, 0.f }, { 5.f, 5.f });
	const auto plain = node(root, 0, { 0.f, 0.f }, { 10.f, 10.f });
	const auto no_ui = registry.create();

	BOOST_TEST(edt::ui_move_blocker(registry, grid).empty());
	BOOST_TEST(edt::ui_move_blocker(registry, header).empty());
	BOOST_TEST(edt::ui_move_blocker(registry, row) == "'cards' places it");
	BOOST_TEST(edt::ui_move_blocker(registry, in_row) == "'cards' places it");
	BOOST_TEST(edt::ui_move_blocker(registry, plain) == "made at run time: its place is not in the file");
	BOOST_TEST(edt::ui_move_blocker(registry, no_ui) == "not a UI element");

	edt::ui_move move;
	const std::vector<entt::entity> blocked{ row, in_row, plain, no_ui };
	move.begin(registry, blocked);
	BOOST_TEST(!move.active());
	BOOST_TEST((edt::ui_gizmo_element(registry, blocked) == entt::entity{ entt::null }));
}

BOOST_FIXTURE_TEST_CASE(ABlockedPrimary_GivesTheGizmoToTheFirstThatCanMove, ui_world)
{
	const auto row = node(root, 1, { 0.f, 0.f }, { 10.f, 10.f });
	registry.emplace<scn::ui_item>(row);
	const auto first = node(root, 2, { 0.f, 0.f }, { 10.f, 10.f });
	const auto second = node(root, 3, { 0.f, 0.f }, { 10.f, 10.f });

	const std::vector<entt::entity> selected{ row, first, second };
	BOOST_TEST((edt::ui_gizmo_element(registry, selected) == first));
	edt::ui_move move;
	move.begin(registry, selected);
	move.update(registry, { 1.f, 1.f });
	BOOST_TEST(move.changes(registry).size() == 2u);
}

BOOST_FIXTURE_TEST_CASE(ASelectedAncestorThatCannotMove_DoesNotHoldItsDescendant, ui_world)
{
	const auto group = registry.create();
	registry.emplace<scn::parent_component>(group, root);
	registry.get_or_emplace<scn::children_component>(root).children.push_back(group);
	registry.emplace<scn::node_id_component>(group, scn::node_id_component{ { 1 } });
	const auto inner = node(group, 2, { 0.f, 0.f }, { 10.f, 10.f });

	edt::ui_move move;
	const std::vector<entt::entity> both{ group, inner };
	move.begin(registry, both);
	move.update(registry, { 3.f, 4.f });
	BOOST_TEST(registry.get<scn::ui_anchor>(inner).offset_min == glm::vec2(3.f, 4.f));
	BOOST_TEST(move.changes(registry).size() == 1u);
}

BOOST_FIXTURE_TEST_CASE(AMove_ShiftsTheOffsetsAndLeavesTheAnchors_DescendantsFollowTheirParent, ui_world)
{
	const auto panel = node(root, 1, { 10.f, 20.f }, { 110.f, 120.f });
	const auto inner = node(panel, 2, { 1.f, 1.f }, { 5.f, 5.f });
	registry.patch<scn::ui_anchor>(panel, [](scn::ui_anchor& anchor) { anchor.max = { 1.f, 1.f }; });

	edt::ui_move move;
	const std::vector<entt::entity> both{ panel, inner };
	move.begin(registry, both);
	move.update(registry, { 3.f, 4.f });
	move.update(registry, { 7.f, 8.f });

	BOOST_TEST(registry.get<scn::ui_anchor>(panel).offset_min == glm::vec2(17.f, 28.f));
	BOOST_TEST(registry.get<scn::ui_anchor>(panel).offset_max == glm::vec2(117.f, 128.f));
	BOOST_TEST(registry.get<scn::ui_anchor>(panel).max == glm::vec2(1.f, 1.f));
	BOOST_TEST(registry.get<scn::ui_anchor>(inner).offset_min == glm::vec2(1.f, 1.f));

	const std::vector<edt::moved_element> moved = move.changes(registry);
	BOOST_REQUIRE(moved.size() == 1u);
	BOOST_TEST(moved[0].path == std::vector<std::uint64_t>{ 1 }, boost::test_tools::per_element());
	BOOST_TEST(moved[0].offset_min == glm::vec2(17.f, 28.f));
}

BOOST_FIXTURE_TEST_CASE(ACancelledMove_PutsTheOffsetsBack_AndAStillOneWritesNothing, ui_world)
{
	const auto panel = node(root, 1, { 10.f, 20.f }, { 110.f, 120.f });
	const std::vector<entt::entity> selected{ panel };

	edt::ui_move move;
	move.begin(registry, selected);
	move.update(registry, { 7.f, 8.f });
	move.cancel(registry);
	BOOST_TEST(registry.get<scn::ui_anchor>(panel).offset_min == glm::vec2(10.f, 20.f));
	BOOST_TEST(!move.active());

	move.begin(registry, selected);
	BOOST_TEST(move.changes(registry).empty());
}

BOOST_FIXTURE_TEST_CASE(TheSelection_TakesTheFilesNodes_AlsoUnderAnInstance_NotThePrefabs, ui_world)
{
	const auto first = node(root, 1, { 0.f, 0.f }, { 10.f, 10.f });
	const auto instance = node(root, 2, { 0.f, 0.f }, { 10.f, 10.f });
	scn::prefab_desc::prefab_node own_file_node;
	scn::prefab_desc::prefab_node listed;
	listed.node_id = 4;
	own_file_node.children.push_back(listed);
	registry.emplace<scn::prefab_instance>(instance, res::tag{}, own_file_node, res::tag{});
	const auto from_prefab = node(instance, 1, { 0.f, 0.f }, { 10.f, 10.f });
	const auto written_here = node(instance, 4, { 0.f, 0.f }, { 10.f, 10.f });
	registry.replace<scn::node_id_component>(from_prefab, scn::node_id_component{ { 2, 1 } });
	registry.replace<scn::node_id_component>(written_here, scn::node_id_component{ { 2, 4 } });

	const std::vector<std::uint64_t> ids{ 1, 2, 4 };
	const auto selected = edt::ui_selection(registry, ids, instance);
	BOOST_TEST(selected.size() == 3u);
	BOOST_TEST((selected.front() == instance));
	BOOST_TEST((std::ranges::find(selected, first) != selected.end()));
	BOOST_TEST((std::ranges::find(selected, written_here) != selected.end()));
	BOOST_TEST((std::ranges::find(selected, from_prefab) == selected.end()));
}

BOOST_FIXTURE_TEST_CASE(ADrag_MovesWhileTheButtonIsDown_AndWritesTheMoveOnceOnRelease, drag_world)
{
	press();
	update(frame({ 53.f, 54.f }));
	BOOST_TEST(written.empty());
	BOOST_TEST(offset() == glm::vec2(13.f, 24.f));

	edt::ui_drag_frame nowhere = frame({});
	nowhere.point.reset();
	update(nowhere);
	BOOST_TEST(offset() == glm::vec2(13.f, 24.f));

	update(frame({ 60.f, 70.f }, false));
	BOOST_REQUIRE(written.size() == 1u);
	BOOST_TEST(written[0].offset_min == glm::vec2(20.f, 40.f));
	BOOST_TEST(!drag.active());
	update(frame({ 90.f, 90.f }));
	BOOST_TEST(written.size() == 1u);
	BOOST_TEST(offset() == glm::vec2(20.f, 40.f));
}

BOOST_FIXTURE_TEST_CASE(AMoveThatIsNotWritten_PutsTheElementsBack, drag_world)
{
	writes = false;
	press();
	update(frame({ 60.f, 70.f }, false));
	BOOST_TEST(written.size() == 1u);
	BOOST_TEST(offset() == glm::vec2(10.f, 20.f));
}

BOOST_FIXTURE_TEST_CASE(ADragOfAnAxis_KeepsTheOtherCoordinate, drag_world)
{
	press(edt::ui_drag_axis::x);
	update(frame({ 60.f, 70.f }));
	BOOST_TEST(offset() == glm::vec2(20.f, 20.f));
	drag.cancel(&registry);

	press(edt::ui_drag_axis::y);
	update(frame({ 60.f, 70.f }));
	BOOST_TEST(offset() == glm::vec2(10.f, 40.f));
}

BOOST_FIXTURE_TEST_CASE(APressAndReleaseInPlace_WritesNothing, drag_world)
{
	press();
	update(frame({ 50.f, 50.f }, false));
	BOOST_TEST(written.empty());
	BOOST_TEST(!drag.active());
}

BOOST_FIXTURE_TEST_CASE(EscALockOrAnotherPrimary_EndTheDragWithTheOffsetsItBeganWith, drag_world)
{
	for (int why = 0; why < 3; ++why) {
		press();
		update(frame({ 60.f, 70.f }));
		BOOST_REQUIRE(offset() == glm::vec2(20.f, 40.f));

		edt::ui_drag_frame stop = frame({ 80.f, 80.f }, false);
		stop.escape = why == 0;
		stop.locked = why == 1;
		if (why == 2) stop.primary = root;
		update(stop);
		BOOST_TEST(written.empty());
		BOOST_TEST(!drag.active());
		BOOST_TEST(offset() == glm::vec2(10.f, 20.f));
	}
}

BOOST_FIXTURE_TEST_CASE(AnotherDocumentMidDrag_EndsItWithoutTouchingTheNewWorld, drag_world)
{
	press();
	entt::registry other;
	const entt::entity same_id = other.create();
	other.emplace<scn::ui_anchor>(same_id);
	edt::ui_drag_frame stop = frame({ 60.f, 70.f }, false);
	stop.world = &other;

	update(stop);
	BOOST_TEST(written.empty());
	BOOST_TEST(!drag.active());
	BOOST_TEST(other.get<scn::ui_anchor>(same_id).offset_min == glm::vec2(0.f, 0.f));

	press();
	stop.world = nullptr;
	update(stop);
	BOOST_TEST(written.empty());
	BOOST_TEST(!drag.active());
}

BOOST_FIXTURE_TEST_CASE(AWorldRebuiltInPlace_IsAnotherWorld, drag_world)
{
	press();
	// A rebuild at the same address: only the stamp in the ctx tells.
	registry = entt::registry{};
	const entt::entity rebuilt = registry.create();
	registry.emplace<scn::ui_anchor>(rebuilt);
	edt::ui_drag_frame stop = frame({ 60.f, 70.f }, false);
	stop.primary = panel;

	update(stop);
	BOOST_TEST(written.empty());
	BOOST_TEST(!drag.active());
	BOOST_TEST(registry.get<scn::ui_anchor>(rebuilt).offset_min == glm::vec2(0.f, 0.f));
}

BOOST_FIXTURE_TEST_CASE(AMovedElement_IsOneUndoStepInTheFile, move_fixture)
{
	BOOST_TEST(editor->on_ui_moved(std::vector<edt::moved_element>{ { { 0xa5 }, { 5.f, 6.f }, { 105.f, 56.f } } }));

	const json::object& own = child(0).components.at("a").overrides;
	BOOST_TEST(vec(own, "offset_min") == glm::vec2(5.f, 6.f));
	BOOST_TEST(vec(own, "offset_max") == glm::vec2(105.f, 56.f));
	BOOST_TEST(vec(own, "max") == glm::vec2(1.f, 1.f));
	BOOST_TEST(scene.is_dirty());

	BOOST_REQUIRE(scene.undo());
	BOOST_TEST(vec(child(0).components.at("a").overrides, "offset_max") == glm::vec2(100.f, 50.f));
	BOOST_TEST(!child(0).components.at("a").overrides.contains("offset_min"));
	BOOST_TEST(!scene.history().can_undo());
	BOOST_REQUIRE(scene.redo());
	BOOST_TEST(vec(child(0).components.at("a").overrides, "offset_min") == glm::vec2(5.f, 6.f));
}

BOOST_FIXTURE_TEST_CASE(AMoveInsideAnInstance_WritesAnOverrideOnTheInstance, move_fixture)
{
	editor->on_ui_moved(std::vector<edt::moved_element>{
		{ { 0xe1, 0xc1 }, { 3.f, 4.f }, { 7.f, 8.f } },
		{ { 0xe1 }, { 20.f, 30.f }, { 30.f, 40.f } } });

	BOOST_TEST(vec(instance_anchor({ 0xc1 }), "offset_min") == glm::vec2(3.f, 4.f));
	BOOST_TEST(vec(instance_anchor({ 0xc1 }), "offset_max") == glm::vec2(7.f, 8.f));
	BOOST_TEST(vec(instance_anchor({}), "offset_min") == glm::vec2(20.f, 30.f));
	BOOST_TEST(vec(instance_anchor({}), "offset_max") == glm::vec2(30.f, 40.f));
	BOOST_TEST(!child(1).overrides.empty());

	BOOST_REQUIRE(scene.undo());
	BOOST_TEST(child(1).overrides.empty());
}

BOOST_FIXTURE_TEST_CASE(AMoveThatFindsNoAnchor_SaysItWroteNothing, move_fixture)
{
	BOOST_TEST(!editor->on_ui_moved(std::vector<edt::moved_element>{ { { 0x99 }, { 5.f, 6.f }, { 7.f, 8.f } } }));
	BOOST_TEST(!scene.is_dirty());
}

BOOST_FIXTURE_TEST_CASE(AMoveWhileEditsAreLocked_WritesNothing, move_fixture)
{
	scene.set_edits_locked(true);
	BOOST_TEST(!editor->on_ui_moved(std::vector<edt::moved_element>{ { { 0xa5 }, { 5.f, 6.f }, { 7.f, 8.f } } }));

	BOOST_TEST(!child(0).components.at("a").overrides.contains("offset_min"));
	BOOST_TEST(!scene.is_dirty());
}

BOOST_AUTO_TEST_SUITE_END()
