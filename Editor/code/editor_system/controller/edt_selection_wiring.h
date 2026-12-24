#pragma once
#include <snk/ecs/ecs_entity.h>
#include <snk/editor/edt_editor_events.h>
#include <functional>
#include <vector>

namespace edt
{
	class scene_hierarchy_panel;
	class inspector_panel;
	class scene_editor;
	class world_controller;
	class selection_service;
	class scene_document;

	// Routes the selection between the hierarchy, the inspector and the viewport through selection_service
	// and editor_events instead of direct callbacks. Sets scene_editor::on_before_modify,
	// world_controller::on_world_switched, the hierarchy's node-selected callback and scene_document's calls around a
	// change: the selection is cleared before the nodes move and made again, by ids, once the world is rebuilt. The returned
	// connections keep the subscriptions alive; subscription order is the order the old callbacks ran in.
	// The hierarchy panel still draws and edits its own selection; a selection made elsewhere is not mirrored
	// into it, only a cleared one is. Play's Stop restores one through scene_hierarchy_panel::select_path.
	[[nodiscard]] std::vector<connection> wire_selection(
		editor_events& events,
		selection_service& service,
		scene_document& state,
		scene_editor& scene_ed,
		world_controller& world_ctrl,
		scene_hierarchy_panel& hierarchy,
		inspector_panel& inspector,
		std::function<void(ecs::entity)> set_viewport_entity);
}
