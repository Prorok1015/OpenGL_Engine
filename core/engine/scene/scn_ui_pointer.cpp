#include <snk/scene/ui/scn_ui_pointer.h>
#include "scn_ui_rects.h"
#include <snk/common/mem_allocator.h>
#include <snk/input/inp_events.hpp>
#include <snk/scene/level/scn_input_displays.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/ui/scn_ui_grid.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/scene/ui/scn_ui_state.h>

#include <boost/json.hpp>
#include <entt/entt.hpp>

#include <cstddef>
#include <memory_resource>
#include <optional>
#include <string_view>
#include <utility>

namespace
{
	constexpr std::size_t k_max_depth = 256;

	struct pointer_memory
	{
		entt::entity hovered = entt::null;
		entt::entity pressed = entt::null;
		// The item of a grid element the press was on; a row that takes another item drops the press.
		std::int32_t item = -1;
		// The same of the focused element.
		std::int32_t focus_item = -1;
		// The last point the pointer was at: what `local` counts from once the cursor is gone.
		glm::vec2 at{ 0.f };
		bool down = false;
	};

	std::string_view name_of(scn::ui_pointer_kind kind)
	{
		switch (kind) {
		case scn::ui_pointer_kind::enter: return "enter";
		case scn::ui_pointer_kind::leave: return "leave";
		case scn::ui_pointer_kind::press: return "press";
		case scn::ui_pointer_kind::release: return "release";
		case scn::ui_pointer_kind::click: return "click";
		}
		return "";
	}

	// The cursor in UI units: the inverse of what the layout does to write the capture regions.
	std::optional<glm::vec2> ui_point(const entt::registry& reg, const scn::display_cursor& cursor, glm::vec2 pixels, glm::vec2 root_size)
	{
		if (!cursor.inside || !reg.valid(cursor.camera)) return std::nullopt;
		const auto* camera = reg.try_get<scn::camera_component>(cursor.camera);
		if (!camera || camera->m_viewport.size.x < 1 || camera->m_viewport.size.y < 1) return std::nullopt;
		const scn::detail::ui_view view = scn::detail::ui_view_of(reg, cursor.camera, root_size);
		return view.origin + pixels / glm::vec2{ camera->m_viewport.size } * view.size;
	}

	std::int32_t item_of(const entt::registry& reg, entt::entity element)
	{
		for (std::size_t depth = 0; element != entt::null && reg.valid(element) && depth < k_max_depth; ++depth) {
			if (const auto* item = reg.try_get<scn::ui_item>(element)) return item->index;
			const auto* parent = reg.try_get<scn::parent_component>(element);
			element = parent ? parent->parent : entt::entity{ entt::null };
		}
		return -1;
	}

	bool holds(glm::vec2 min, glm::vec2 max, glm::vec2 at)
	{
		return at.x >= min.x && at.y >= min.y && at.x < max.x && at.y < max.y;
	}

	// The topmost element that takes the pointer at `at`: a later one of the tree is drawn over an earlier one.
	entt::entity element_at(const entt::registry& reg, entt::entity root, glm::vec2 at, std::size_t nodes)
	{
		entt::entity found = entt::null;
		std::pmr::vector<std::pair<entt::entity, std::size_t>> stack(ds::frame_allocator());
		stack.reserve(nodes);
		stack.emplace_back(root, 0);
		while (!stack.empty()) {
			const auto [entity, depth] = stack.back();
			stack.pop_back();
			if (!reg.valid(entity)) continue;
			if (const auto* rect = reg.try_get<scn::ui_rect>(entity); rect && reg.all_of<scn::ui_capture>(entity)
				&& !reg.all_of<scn::hidden_component>(entity) && holds(rect->min, rect->max, at)) {
				const auto* clip = reg.try_get<scn::ui_clip_rect>(entity);
				if (!clip || holds(clip->min, clip->max, at)) found = entity;
			}
			const auto* kids = depth < k_max_depth ? reg.try_get<scn::children_component>(entity) : nullptr;
			if (!kids) continue;
			for (auto it = kids->children.rbegin(); it != kids->children.rend(); ++it) stack.emplace_back(*it, depth + 1);
		}
		return found;
	}

	bool takes_pointer(const entt::registry& reg, entt::entity element)
	{
		return element != entt::null && reg.valid(element) && reg.all_of<scn::ui_capture, scn::ui_rect>(element);
	}

	bool is_disabled(const entt::registry& reg, entt::entity element)
	{
		return element != entt::null && scn::ui_states_of(reg, element).has(scn::ui_state_flag::disabled);
	}

	// Whether a press on the element goes on.
	bool holds_press(const entt::registry& reg, entt::entity element)
	{
		return takes_pointer(reg, element) && !reg.all_of<scn::hidden_component>(element) && !is_disabled(reg, element);
	}

	bool keeps_focus(const entt::registry& reg, entt::entity element, std::int32_t item)
	{
		if (!reg.valid(element) || reg.all_of<scn::hidden_component>(element) || is_disabled(reg, element)) return false;
		const auto* capture = reg.try_get<scn::ui_capture>(element);
		return capture && capture->focusable && item_of(reg, element) == item;
	}

	// The world lets go of the keys it holds at once, and does not see them again until they are released.
	void drop_focus(entt::registry& reg)
	{
		reg.ctx().erase<scn::ui_focus>();
		auto* input = reg.ctx().find<inp::input_state>();
		if (!input) return;
		scn::dropped_keys dropped;
		for (std::size_t k = 0; k < input->keyboard.size(); ++k) dropped.keys.set(k, input->keyboard[k]);
		input->keyboard = {};
		if (dropped.keys.any()) reg.ctx().insert_or_assign(dropped);
	}

	void ui_pointer_system(entt::registry& reg, ecs::event_writer<scn::ui_pointer_event>& events)
	{
		const auto* cursor = reg.ctx().find<scn::display_cursor>();
		auto* memory = reg.ctx().find<pointer_memory>();
		if (!cursor && !memory) return;
		if (const auto* focus = reg.ctx().find<scn::ui_focus>(); focus && memory && !keeps_focus(reg, focus->element, memory->focus_item)) {
			drop_focus(reg);
		}
		if (!memory) memory = &reg.ctx().emplace<pointer_memory>();
		const auto* input = reg.ctx().find<inp::input_state>();

		entt::entity hovered = entt::null;
		glm::vec2 at = memory->at;
		if (cursor && input) {
			const scn::detail::ui_world_order order = scn::detail::walk_ui_world(reg);
			if (const auto base = scn::detail::ui_layout_base_of(reg, order)) {
				if (const auto point = ui_point(reg, *cursor, input->mouse_pos, base->size)) {
					at = memory->at = *point;
					hovered = element_at(reg, base->root, at, order.nodes);
					// It is still the one on top: what lies under it hears nothing either.
					if (is_disabled(reg, hovered)) hovered = entt::null;
				}
			}
		}
		const auto say = [&](entt::entity element, scn::ui_pointer_kind kind) {
			if (!events.bound() || !takes_pointer(reg, element)) return;
			const auto& rect = reg.get<scn::ui_rect>(element);
			events.emit(scn::ui_pointer_event{ element, kind, at - rect.min });
		};
		if (hovered != memory->hovered) {
			say(memory->hovered, scn::ui_pointer_kind::leave);
			say(hovered, scn::ui_pointer_kind::enter);
			memory->hovered = hovered;
		}
		const bool down = cursor && input && input->mouse[static_cast<std::size_t>(core::inp::MOUSE_BUTTONS::LEFT)];
		if (memory->pressed != entt::null && (!holds_press(reg, memory->pressed) || item_of(reg, memory->pressed) != memory->item)) {
			say(memory->pressed, scn::ui_pointer_kind::release);
			memory->pressed = entt::null;
		}
		if (down && !memory->down) {
			// Only a button that went down over what takes it: not one that was held when the cursor came.
			if (cursor->may_press) {
				memory->pressed = hovered;
				memory->item = item_of(reg, hovered);
				say(hovered, scn::ui_pointer_kind::press);
				const auto* capture = hovered != entt::null ? reg.try_get<scn::ui_capture>(hovered) : nullptr;
				if (capture && capture->focusable) {
					reg.ctx().insert_or_assign(scn::ui_focus{ hovered });
					memory->focus_item = memory->item;
				} else if (reg.ctx().contains<scn::ui_focus>()) {
					drop_focus(reg);
				}
			}
		} else if (!down && memory->down) {
			say(memory->pressed, scn::ui_pointer_kind::release);
			if (memory->pressed == hovered) say(hovered, scn::ui_pointer_kind::click);
			memory->pressed = entt::null;
		}
		memory->down = down;
		scn::detail::write_ui_states(reg, hovered, memory->pressed);
	}
}

std::string scn::ui_pointer_event_json(const ui_pointer_event& event)
{
	boost::json::object out;
	out["element"] = event.element == entt::null ? boost::json::value{} : boost::json::value(entt::to_integral(event.element));
	out["kind"] = name_of(event.kind);
	out["local"] = boost::json::array{ event.local.x, event.local.y };
	return boost::json::serialize(out);
}

void scn::init_ui_pointer_system(ecs::system_factory& factory)
{
	factory.register_system<&ui_pointer_system>("scn::ui_pointer", { .phase = ecs::phase::pre_update });
}
