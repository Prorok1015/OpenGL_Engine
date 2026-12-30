#include <snk/scene/ui/scn_ui_pointer.h>
#include "scn_ui_rects.h"
#include <snk/common/mem_allocator.h>
#include <snk/config/cfg_variables.h>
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
#include <glm/geometric.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory_resource>
#include <optional>
#include <string_view>
#include <utility>

namespace
{
	constexpr std::size_t k_max_depth = 256;

	// UI units, so both keep their size on the interface at any scale and on a monitor in the scene.
	CFG_VAR_DEF_FLOAT(cfg_ui_wheel_step, "ui/wheel_step", 80.0f);
	CFG_VAR_DEF_FLOAT(cfg_ui_drag_threshold, "ui/drag_threshold", 8.0f);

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
		// What the press went down on, an element or a scroll container, and where.
		entt::entity press_node = entt::null;
		glm::vec2 press_at{ 0.f };
		// The container a drag of the pointer moves, and its offset when the drag began.
		entt::entity scrolling = entt::null;
		glm::vec2 scroll_from{ 0.f };
		// The element a move from this press would drag, the item it then showed, and whether the drag is on.
		entt::entity drag_source = entt::null;
		std::int32_t source_item = -1;
		bool dragging = false;
		glm::vec2 dragged_at{ 0.f };
		// The ctx holds a reference to it: an owned ctx value is a heap allocation at every start of a drag.
		scn::ui_drag drag{ entt::null };
	};

	std::string_view name_of(scn::ui_pointer_kind kind)
	{
		switch (kind) {
		case scn::ui_pointer_kind::enter: return "enter";
		case scn::ui_pointer_kind::leave: return "leave";
		case scn::ui_pointer_kind::press: return "press";
		case scn::ui_pointer_kind::release: return "release";
		case scn::ui_pointer_kind::click: return "click";
		case scn::ui_pointer_kind::drag_start: return "drag_start";
		case scn::ui_pointer_kind::drag_move: return "drag_move";
		case scn::ui_pointer_kind::drop: return "drop";
		case scn::ui_pointer_kind::drag_cancel: return "drag_cancel";
		}
		return "";
	}

	// The cursor in UI units, also beside what the display shows: the inverse of what the layout does to write the capture
	// regions.
	std::optional<glm::vec2> ui_point(const entt::registry& reg, const scn::display_cursor& cursor, glm::vec2 pixels, glm::vec2 root_size)
	{
		if (!reg.valid(cursor.camera)) return std::nullopt;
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

	enum class hit : std::uint8_t { elements, elements_and_scrolls };

	// The topmost element that takes the pointer at `at`, or with it the scroll containers: a later one of the tree is drawn
	// over an earlier one. `aside` and what is under it do not count.
	entt::entity element_at(const entt::registry& reg, entt::entity root, glm::vec2 at, std::size_t nodes, hit what = hit::elements,
		entt::entity aside = entt::null)
	{
		entt::entity found = entt::null;
		std::pmr::vector<std::pair<entt::entity, std::size_t>> stack(ds::frame_allocator());
		stack.reserve(nodes);
		stack.emplace_back(root, 0);
		while (!stack.empty()) {
			const auto [entity, depth] = stack.back();
			stack.pop_back();
			if (!reg.valid(entity) || entity == aside) continue;
			if (const auto* rect = reg.try_get<scn::ui_rect>(entity); rect
				&& (reg.all_of<scn::ui_capture>(entity)
					|| (what == hit::elements_and_scrolls && reg.any_of<scn::ui_scroll, scn::ui_scroll_area>(entity)))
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

	// The nearest element from `from` up that a move of the pointer drags.
	entt::entity draggable_of(const entt::registry& reg, entt::entity from)
	{
		for (std::size_t depth = 0; from != entt::null && reg.valid(from) && depth < k_max_depth; ++depth) {
			if (const auto* capture = reg.try_get<scn::ui_capture>(from);
				capture && capture->draggable && holds_press(reg, from)) {
				return from;
			}
			const auto* parent = reg.try_get<scn::parent_component>(from);
			from = parent ? parent->parent : entt::entity{ entt::null };
		}
		return entt::null;
	}

	// Of a ui_scroll_area, or of a list, which moves along y alone.
	struct scroll_range
	{
		glm::vec2 offset{ 0.f };
		glm::vec2 max{ 0.f };
	};

	std::optional<scroll_range> scroll_of(const entt::registry& reg, entt::entity container)
	{
		if (const auto* area = reg.try_get<scn::ui_scroll_area>(container)) return scroll_range{ area->offset, area->max };
		if (const auto* list = reg.try_get<scn::ui_scroll>(container)) return scroll_range{ { 0.f, list->offset }, { 0.f, list->max } };
		return std::nullopt;
	}

	// The nearest container from `from` up whose offset can move by the sign of `by` along `axis`; a disabled one does not scroll.
	entt::entity scroller_of(const entt::registry& reg, entt::entity from, int axis, float by)
	{
		for (std::size_t depth = 0; from != entt::null && reg.valid(from) && depth < k_max_depth; ++depth) {
			if (const auto range = scroll_of(reg, from); range && !is_disabled(reg, from)
				&& (by > 0.f ? range->offset[axis] < range->max[axis] : by < 0.f && range->offset[axis] > 0.f)) {
				return from;
			}
			const auto* parent = reg.try_get<scn::parent_component>(from);
			from = parent ? parent->parent : entt::entity{ entt::null };
		}
		return entt::null;
	}

	// Whether a container from `from` up, short of `stop`, has somewhere to scroll along `axis`.
	bool scrolls_below(const entt::registry& reg, entt::entity from, entt::entity stop, int axis)
	{
		for (std::size_t depth = 0; from != entt::null && from != stop && reg.valid(from) && depth < k_max_depth; ++depth) {
			if (const auto range = scroll_of(reg, from); range && !is_disabled(reg, from) && range->max[axis] > 0.f) return true;
			const auto* parent = reg.try_get<scn::parent_component>(from);
			from = parent ? parent->parent : entt::entity{ entt::null };
		}
		return false;
	}

	void scroll_to_offset(entt::registry& reg, entt::entity container, glm::vec2 offset)
	{
		if (const auto* area = reg.try_get<scn::ui_scroll_area>(container)) {
			scn::ui_scroll_area next = *area;
			next.offset = glm::clamp(offset, glm::vec2{ 0.f }, glm::max(next.max, glm::vec2{ 0.f }));
			if (next.offset != area->offset) reg.replace<scn::ui_scroll_area>(container, next);
			return;
		}
		const scn::ui_scroll& now = reg.get<scn::ui_scroll>(container);
		const scn::ui_scroll next{ std::clamp(offset.y, 0.f, std::max(now.max, 0.f)), now.max };
		if (next != now) reg.replace<scn::ui_scroll>(container, next);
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

		// Also for an element that is gone: whoever shows what is dragged has to hear the end.
		const auto say_drag = [&](entt::entity element, scn::ui_pointer_kind kind, entt::entity target) {
			if (!events.bound()) return;
			const auto* rect = reg.valid(element) ? reg.try_get<scn::ui_rect>(element) : nullptr;
			events.emit(scn::ui_pointer_event{ element, kind, rect ? memory->at - rect->min : glm::vec2{ 0.f }, target });
		};
		const auto end_drag = [&] {
			memory->dragging = false;
			memory->pressed = entt::null;
			memory->press_node = entt::null;
			memory->drag_source = entt::null;
			reg.ctx().erase<scn::ui_drag>();
		};
		if (memory->dragging && (!cursor || !input || !reg.ctx().contains<scn::ui_drag>() || !holds_press(reg, memory->drag_source)
			|| item_of(reg, memory->drag_source) != memory->source_item)) {
			const entt::entity source = memory->drag_source;
			say_drag(source, scn::ui_pointer_kind::drag_cancel, entt::null);
			say_drag(source, scn::ui_pointer_kind::release, entt::null);
			end_drag();
		}
		const entt::entity aside = memory->dragging ? memory->drag_source : entt::entity{ entt::null };

		entt::entity hovered = entt::null;
		// What a wheel or a drag starts from, disabled elements too: the list under one still scrolls.
		entt::entity under = entt::null;
		glm::vec2 at = memory->at;
		if (cursor && input) {
			const scn::detail::ui_world_order order = scn::detail::walk_ui_world(reg);
			if (const auto base = scn::detail::ui_layout_base_of(reg, order)) {
				if (const auto point = ui_point(reg, *cursor, input->mouse_pos, base->size)) {
					at = memory->at = *point;
					if (cursor->inside) {
						hovered = element_at(reg, base->root, at, order.nodes, hit::elements, aside);
						// It is still the one on top: what lies under it hears nothing either.
						if (is_disabled(reg, hovered)) hovered = entt::null;
						const bool starts = input->scroll != glm::vec2{ 0.f } || (cursor->may_press && !memory->down);
						if (starts) under = element_at(reg, base->root, at, order.nodes, hit::elements_and_scrolls, aside);
					}
				}
			}
		}
		if (input && under != entt::null && input->scroll != glm::vec2{ 0.f }) {
			// A turn of the wheel away from the user moves the content down, towards its start.
			glm::vec2 by = -input->scroll * std::max(*cfg_ui_wheel_step, 0.f);
			// Over a plain list, with nothing that goes sideways, Shift changes nothing.
			if (cursor->shift && by.x == 0.f && scrolls_below(reg, under, entt::null, 0)) by = { by.y, 0.f };
			for (int axis = 0; axis < 2; ++axis) {
				const entt::entity container = scroller_of(reg, under, axis, by[axis]);
				if (container == entt::null) continue;
				glm::vec2 offset = scroll_of(reg, container)->offset;
				offset[axis] += by[axis];
				scroll_to_offset(reg, container, offset);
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
		if (!memory->dragging && memory->pressed != entt::null && (!holds_press(reg, memory->pressed) || item_of(reg, memory->pressed) != memory->item)) {
			say(memory->pressed, scn::ui_pointer_kind::release);
			memory->pressed = entt::null;
		}
		if (down && memory->down && memory->dragging) {
			if (at != memory->dragged_at) {
				say_drag(memory->drag_source, scn::ui_pointer_kind::drag_move, hovered);
				memory->dragged_at = at;
			}
		} else if (down && memory->down && memory->drag_source != entt::null) {
			const entt::entity source = memory->drag_source;
			if (glm::distance(at, memory->press_at) > std::max(*cfg_ui_drag_threshold, 0.f) && holds_press(reg, source)
				&& item_of(reg, source) == memory->source_item) {
				// The press was on something inside the source: that one lets go, and the source is what is held.
				if (memory->pressed != source) say(memory->pressed, scn::ui_pointer_kind::release);
				memory->pressed = source;
				memory->item = memory->source_item;
				memory->dragging = true;
				memory->dragged_at = at;
				memory->drag.element = source;
				reg.ctx().emplace<scn::ui_drag&>(memory->drag);
				// The source was under the pointer until now, and is not a target.
				const scn::detail::ui_world_order order = scn::detail::walk_ui_world(reg);
				if (const auto base = scn::detail::ui_layout_base_of(reg, order); base && cursor->inside) {
					hovered = element_at(reg, base->root, at, order.nodes, hit::elements, source);
					if (is_disabled(reg, hovered)) hovered = entt::null;
					if (hovered != memory->hovered) {
						say(memory->hovered, scn::ui_pointer_kind::leave);
						say(hovered, scn::ui_pointer_kind::enter);
						memory->hovered = hovered;
					}
				}
				say_drag(source, scn::ui_pointer_kind::drag_start, hovered);
			}
		} else if (down && memory->down && memory->press_node != entt::null) {
			const glm::vec2 by = memory->press_at - at;
			if (memory->scrolling == entt::null) {
				const int longer = std::abs(by.x) > std::abs(by.y) ? 0 : 1;
				for (const int axis : { longer, 1 - longer }) {
					if (std::abs(by[axis]) <= std::max(*cfg_ui_drag_threshold, 0.f)) continue;
					memory->scrolling = scroller_of(reg, memory->press_node, axis, by[axis]);
					if (memory->scrolling != entt::null) break;
				}
				if (memory->scrolling != entt::null) {
					memory->scroll_from = scroll_of(reg, memory->scrolling)->offset;
					// The press became a scroll: no click.
					say(memory->pressed, scn::ui_pointer_kind::release);
					memory->pressed = entt::null;
				}
			}
			if (memory->scrolling != entt::null && (!reg.valid(memory->scrolling) || !scroll_of(reg, memory->scrolling)
				|| is_disabled(reg, memory->scrolling) || reg.all_of<scn::hidden_component>(memory->scrolling))) {
				// Gone from under the pointer: the drag is over.
				memory->scrolling = entt::null;
				memory->press_node = entt::null;
			}
			if (memory->scrolling != entt::null) scroll_to_offset(reg, memory->scrolling, memory->scroll_from + by);
		}
		if (down && !memory->down) {
			memory->scrolling = entt::null;
			memory->press_node = cursor->may_press ? under : entt::entity{ entt::null };
			memory->press_at = at;
			memory->drag_source = cursor->may_press ? draggable_of(reg, hovered) : entt::entity{ entt::null };
			// The nearer wins: a container between the pointer and the draggable around it scrolls, and nothing is dragged.
			if (memory->drag_source != entt::null && (scrolls_below(reg, memory->press_node, memory->drag_source, 0)
					|| scrolls_below(reg, memory->press_node, memory->drag_source, 1))) {
				memory->drag_source = entt::null;
			}
			memory->source_item = item_of(reg, memory->drag_source);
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
		} else if (!down && memory->down && memory->dragging) {
			say_drag(memory->drag_source, scn::ui_pointer_kind::drop, hovered);
			say_drag(memory->drag_source, scn::ui_pointer_kind::release, entt::null);
			end_drag();
		} else if (!down && memory->down) {
			say(memory->pressed, scn::ui_pointer_kind::release);
			if (memory->pressed == hovered) say(hovered, scn::ui_pointer_kind::click);
			memory->pressed = entt::null;
			memory->press_node = entt::null;
			memory->drag_source = entt::null;
			memory->scrolling = entt::null;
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
	if (event.kind >= ui_pointer_kind::drag_start) {
		out["target"] = event.target == entt::null ? boost::json::value{} : boost::json::value(entt::to_integral(event.target));
	}
	return boost::json::serialize(out);
}

void scn::init_ui_pointer_system(ecs::system_factory& factory)
{
	factory.register_system<&ui_pointer_system>("scn::ui_pointer", { .phase = ecs::phase::pre_update });
}
