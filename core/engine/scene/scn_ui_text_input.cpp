#include <snk/scene/ui/scn_ui_text_input.h>
#include "scn_ui_rects.h"
#include "scn_ui_text_editing.h"
#include <snk/common/ds/ds_store.hpp>
#include <snk/common/mem_allocator.h>
#include <snk/ecs/ecs_channel.hpp>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_text.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/scene/ui/scn_ui_pointer.h>
#include <entt/entt.hpp>
#include <format>
#include <memory_resource>
#include <string>
#include <utility>

namespace
{
	constexpr float k_caret_width = 2.f;

	// World ctx: the field that had the focus in the last frame.
	struct ui_text_memory
	{
		entt::entity focused = entt::null;
	};

	class ui_text_input_system final : public ecs::system_interface
	{
	public:
		explicit ui_text_input_system(ds::app_data_storage& services) : m_services(services) {}

		void update(entt::registry& reg, const ecs::event_reader<scn::ui_pointer_event>& pointer,
			ecs::event_writer<scn::ui_text_event>& events)
		{
			reg.ctx().emplace<scn::detail::ui_text_ran>();
			const entt::entity focused = scn::ui_edits_text(reg) ? reg.ctx().get<scn::ui_focus>().element : entt::entity{ entt::null };
			auto& memory = reg.ctx().emplace<ui_text_memory>();
			const auto say = [&events](entt::entity element, scn::ui_text_kind kind) {
				if (events.bound()) events.emit(scn::ui_text_event{ element, kind });
			};
			const entt::entity before = std::exchange(memory.focused, focused);
			const auto* typed = reg.ctx().find<inp::text_input>();
			if (before != focused) {
				if (before != entt::null && reg.valid(before)) {
					// The Escape that ended the focus came in the frame the field lost it.
					if (typed && escaped(*typed)) say(before, scn::ui_text_kind::cancelled);
					say(before, scn::ui_text_kind::focus_lost);
				}
				if (focused != entt::null) {
					// A field entered starts with the caret after its text.
					auto& edit = reg.get_or_emplace<scn::ui_text_edit>(focused);
					edit.cursor = edit.anchor = static_cast<std::uint32_t>(reg.get<scn::ui_text_input>(focused).value.size());
					say(focused, scn::ui_text_kind::focus_gained);
				}
			}
			if (focused != entt::null) place_caret(reg, focused, pointer);
			for (const auto [element, input] : reg.view<const scn::ui_text_input>().each()) {
				// Nothing types into it and it shows its value: no copy of the value and no measuring every frame.
				if (element != focused && element != before && shows_value(reg, element, input.value)) continue;
				auto& edit = reg.get_or_emplace<scn::ui_text_edit>(element);
				scn::ui_text_edit next = edit;
				std::string value = input.value;
				scn::detail::text_edit_result result;
				if (element == focused && typed) result = scn::detail::edit_text(value, input.max_length, next, typed->events);
				else scn::detail::fit_text(value, input.max_length, next);
				if (next != edit) reg.replace<scn::ui_text_edit>(element, next);
				if (!result.copied.empty()) {
					if (auto* taken = reg.ctx().find<inp::text_input>()) taken->copied = std::move(result.copied);
				}
				if (value != input.value) reg.patch<scn::ui_text_input>(element, [&value](scn::ui_text_input& field) { field.value = std::move(value); });
				if (result.changed) say(element, scn::ui_text_kind::changed);
				if (result.submitted) say(element, scn::ui_text_kind::submitted);
				if (result.cancelled) say(element, scn::ui_text_kind::cancelled);
				show(reg, element, element == focused);
			}
		}

	private:
		static bool escaped(const inp::text_input& typed)
		{
			return std::ranges::any_of(typed.events, [](const inp::text_event& event) {
				return event.what == inp::text_event::kind::key && event.key == inp::KEYBOARD_BUTTONS::ESCAPE;
			});
		}

		// A press puts the caret where the pointer is; a drag from it selects.
		void place_caret(entt::registry& reg, entt::entity element, const ecs::event_reader<scn::ui_pointer_event>& pointer) const
		{
			for (const auto& envelope : pointer.events()) {
				const scn::ui_pointer_event& event = envelope.payload;
				const bool press = event.kind == scn::ui_pointer_kind::press;
				const bool drag = event.kind == scn::ui_pointer_kind::drag_start || event.kind == scn::ui_pointer_kind::drag_move;
				if (event.element != element || (!press && !drag)) continue;
				const entt::entity label = scn::find_node(reg, element, "text");
				const auto* text = label == entt::null ? nullptr : reg.try_get<scn::text_component>(label);
				const auto* field = reg.try_get<scn::ui_rect>(element);
				const auto* line = text ? reg.try_get<scn::ui_rect>(label) : nullptr;
				if (!field || !line) continue;
				const std::string_view value = reg.get<scn::ui_text_input>(element).value;
				const auto at = static_cast<std::uint32_t>(scn::detail::boundary_nearest(value, field->min.x + event.local.x - line->min.x,
					[this, text](std::string_view part) { return width_of(*text, part); }));
				// A field that appeared and was pressed in one frame has none yet.
				const scn::ui_text_edit edit = reg.get_or_emplace<scn::ui_text_edit>(element);
				const auto* cursor = reg.ctx().find<scn::display_cursor>();
				scn::ui_text_edit next = edit;
				next.cursor = at;
				if (press && !(cursor && cursor->shift)) next.anchor = at;
				if (next != edit) reg.replace<scn::ui_text_edit>(element, next);
			}
		}

		// The shift of the line that keeps the caret, `cursor` from its start, within `visible`; none for a field out of focus.
		float scroll_for(const scn::text_component& style, std::string_view value, float scroll, float cursor, float visible) const
		{
			if (!(visible > k_caret_width)) return 0.f;
			scroll = std::clamp(scroll, cursor + k_caret_width - visible, cursor);
			return std::clamp(scroll, 0.f, std::max(width_of(style, value) + k_caret_width - visible, 0.f));
		}

		static bool shows_value(const entt::registry& reg, entt::entity element, std::string_view value)
		{
			const entt::entity label = scn::find_node(reg, element, "text");
			const auto* text = label == entt::null ? nullptr : reg.try_get<scn::text_component>(label);
			return text && text->text == value && reg.all_of<scn::ui_text_edit>(element);
		}

		// The measured size ends at the last visible glyph, so the spaces before the caret are measured with a mark after them.
		float width_of(const scn::text_component& style, std::string_view text) const
		{
			if (text.empty()) return 0.f;
			std::pmr::string marked(text, ds::frame_allocator());
			marked += '|';
			return std::max(measured(style, marked) - measured(style, "|"), 0.f);
		}

		float measured(const scn::text_component& style, std::string_view text) const
		{
			scn::text_measure_request request;
			request.text = text;
			request.font = style.font;
			request.size = style.size;
			request.wrap = scn::text_wrap::none;
			return scn::measure_text(m_services, request).size.x;
		}

		// A bar of the field from `left` to `right`, in units from the text's own left edge; hidden unless `shown`.
		static void place_bar(entt::registry& reg, entt::entity bar, float left, float right, bool shown)
		{
			if (bar == entt::null) return;
			if (shown == reg.all_of<scn::hidden_component>(bar)) scn::set_visible(reg, bar, shown);
			const auto* anchor = reg.try_get<scn::ui_anchor>(bar);
			if (!shown || !anchor || (anchor->offset_min.x == left && anchor->offset_max.x == right)) return;
			reg.patch<scn::ui_anchor>(bar, [left, right](scn::ui_anchor& placed) {
				placed.offset_min.x = left;
				placed.offset_max.x = right;
			});
		}

		void show(entt::registry& reg, entt::entity element, bool focused) const
		{
			const auto& field = reg.get<scn::ui_text_input>(element);
			const scn::ui_text_edit edit = reg.get<scn::ui_text_edit>(element);
			const entt::entity label = scn::find_node(reg, element, "text");
			const auto* text = label == entt::null ? nullptr : reg.try_get<scn::text_component>(label);
			if (!text) return;
			if (text->text != field.value) {
				reg.patch<scn::text_component>(label, [&field](scn::text_component& shown) { shown.text = field.value; });
			}
			const scn::text_component& style = reg.get<scn::text_component>(label);
			const std::string_view value = field.value;
			const float width = width_of(style, value.substr(0, edit.cursor));
			const auto* line = reg.try_get<scn::ui_rect>(label);
			const float scroll = focused && line ? scroll_for(style, value, edit.scroll, width, line->max.x - line->min.x) : 0.f;
			const auto* anchor = reg.try_get<scn::ui_anchor>(label);
			const float start = (anchor ? anchor->offset_min.x + edit.scroll : 0.f) - scroll;
			const float cursor = start + width;
			const float other = start + width_of(style, value.substr(0, edit.anchor));
			if (scroll != edit.scroll && anchor) {
				const float moved = edit.scroll - scroll;
				reg.patch<scn::ui_anchor>(label, [moved](scn::ui_anchor& placed) {
					placed.offset_min.x += moved;
					placed.offset_max.x += moved;
				});
				scn::ui_text_edit next = edit;
				next.scroll = scroll;
				reg.replace<scn::ui_text_edit>(element, next);
			}
			place_bar(reg, scn::find_node(reg, element, "caret"), cursor, cursor + k_caret_width, focused);
			place_bar(reg, scn::find_node(reg, element, "selection"), std::min(cursor, other), std::max(cursor, other),
				focused && edit.cursor != edit.anchor);
		}

		ds::app_data_storage& m_services;
	};
}

bool scn::ui_edits_text(const entt::registry& reg)
{
	const auto* focus = reg.ctx().find<ui_focus>();
	return focus && reg.valid(focus->element) && reg.all_of<ui_text_input>(focus->element);
}

void scn::assemble_ui_text_input(entt::registry& reg, entt::entity e, const ui_text_input_desc& desc, std::string_view)
{
	reg.emplace_or_replace<scn::ui_text_input>(e, scn::ui_text_input{ desc.value, desc.max_length });
}

std::string scn::ui_text_event_json(const ui_text_event& event)
{
	constexpr std::array<std::string_view, 5> names{ "changed", "submitted", "cancelled", "focus_gained", "focus_lost" };
	return std::format(R"({{"element":{},"kind":"{}"}})", entt::to_integral(event.element), names[static_cast<std::size_t>(event.kind)]);
}

void scn::init_ui_text_input_system(ecs::system_factory& factory, ds::app_data_storage& services)
{
	factory.register_system<&ui_text_input_system::update, ui_text_input_system>("scn::ui_text_input",
		{ .phase = ecs::phase::post_update, .after = { "scn::ui_grid" }, .before = { "scn::ui_layout" } }, std::ref(services));
}
