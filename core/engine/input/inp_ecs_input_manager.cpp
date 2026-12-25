#include <snk/input/inp_ecs_input_manager.h>
#include <snk/input/inp_action_state.h>
#include <snk/core_input/inp_keyboard_event.hpp>
#include <snk/input/inp_events.hpp>
#include <snk/ecs/ecs_system.h>

void inp::register_ecs_input_system(ecs::system_factory& factory, std::shared_ptr<ecs_input_manager> manager)
{
	factory.register_system<&ecs_input_manager::update_input_state_system>("inp::update_input_state",
		{ .phase = ecs::phase::input, .run_in_edit = true }, std::move(manager));
	factory.register_system<&inp::update_and_trace_actions_system>("inp::update_actions",
		{ .phase = ecs::phase::input, .after = { "inp::update_input_state" } });
}

void inp::ecs_input_manager::on_focus_lost(wnd::handle)
{
	// The cursor ends where its last event put it, whatever still waited before it.
	for (auto event = m_pending.rbegin(); event != m_pending.rend(); ++event) {
		if (event->what == pending_event::kind::cursor) {
			apply_cursor(event->value);
			break;
		}
	}
	m_pending.clear();
	// A release counts as this frame's change: a press right after it waits, and the release is seen.
	for (std::size_t i = 0; i < m_raw.keyboard.size(); ++i) {
		if (m_raw.keyboard[i]) m_keys_changed.set(i);
	}
	for (std::size_t i = 0; i < m_raw.mouse.size(); ++i) {
		if (m_raw.mouse[i]) m_buttons_changed.set(i);
	}
	m_raw.keyboard.fill(false);
	m_raw.mouse.fill(false);
}

bool inp::ecs_input_manager::on_handle_event(wnd::handle win, const inp::input_event& evt)
{
	if (const auto* payload = evt.get_payload<core::inp::keyboard_event>()) {
		queue_change(pending_event::kind::key, static_cast<std::uint16_t>(payload->key), payload->action == core::inp::KEY_ACTION::DOWN);
	} else if (const auto* payload = evt.get_payload<core::inp::mouse_click_event>()) {
		queue_change(pending_event::kind::button, static_cast<std::uint16_t>(payload->key), payload->action == core::inp::KEY_ACTION::DOWN);
	} else if (const auto* payload = evt.get_payload<core::inp::cursor_move_event>()) {
		queue_motion(pending_event::kind::cursor, payload->pos);
	} else if (const auto* payload = evt.get_payload<core::inp::scroll_move_event>()) {
		queue_motion(pending_event::kind::scroll, payload->direction);
	}
	apply_pending();
	return false;
}

void inp::ecs_input_manager::reset_frame_deltas()
{
	m_raw.scroll = glm::vec2{};
	m_raw.mouse_prev = m_raw.mouse_pos;
	m_raw.mouse_dir = glm::vec2{};
	m_keys_changed.reset();
	m_buttons_changed.reset();
	apply_pending();
}

void inp::ecs_input_manager::queue_change(pending_event::kind what, std::uint16_t index, bool down)
{
	bool last = what == pending_event::kind::key ? m_raw.keyboard[index] : m_raw.mouse[index];
	std::size_t waiting = 0;
	std::size_t newest = 0;
	for (std::size_t i = 0; i < m_pending.size(); ++i) {
		if (m_pending[i].what == what && m_pending[i].index == index) {
			last = m_pending[i].down;
			newest = i;
			++waiting;
		}
	}
	// A repeat of a held key, a second release: no change.
	if (down == last) return;
	if (waiting < k_max_pending_changes) {
		m_pending.push_back({ what, index, down });
		return;
	}
	m_pending.erase(m_pending.begin() + static_cast<std::ptrdiff_t>(newest));
	merge_at(newest);
}

void inp::ecs_input_manager::queue_motion(pending_event::kind what, glm::vec2 value)
{
	m_pending.push_back({ what, 0, false, value });
	merge_at(m_pending.size() - 1);
}

// Cursor steps next to each other are one step to the later place, wheel turns next to each other add up.
void inp::ecs_input_manager::merge_at(std::size_t at)
{
	if (at == 0 || at >= m_pending.size()) return;
	pending_event& before = m_pending[at - 1];
	const pending_event& here = m_pending[at];
	if (before.what != here.what) return;
	if (here.what == pending_event::kind::cursor) {
		before.value = here.value;
	} else if (here.what == pending_event::kind::scroll) {
		before.value += here.value;
	} else {
		return;
	}
	m_pending.erase(m_pending.begin() + static_cast<std::ptrdiff_t>(at));
}

void inp::ecs_input_manager::apply_pending()
{
	std::size_t applied = 0;
	for (; applied < m_pending.size(); ++applied) {
		const pending_event& event = m_pending[applied];
		if (event.what == pending_event::kind::key) {
			if (m_keys_changed.test(event.index)) break;
			m_keys_changed.set(event.index);
			m_raw.keyboard[event.index] = event.down;
		} else if (event.what == pending_event::kind::button) {
			if (m_buttons_changed.test(event.index)) break;
			m_buttons_changed.set(event.index);
			m_raw.mouse[event.index] = event.down;
		} else if (event.what == pending_event::kind::cursor) {
			if (m_buttons_changed.any()) break;
			apply_cursor(event.value);
		} else {
			m_raw.scroll += event.value;
		}
	}
	m_pending.erase(m_pending.begin(), m_pending.begin() + static_cast<std::ptrdiff_t>(applied));
}

void inp::ecs_input_manager::apply_cursor(glm::vec2 pos)
{
	// Where the cursor was before its first event is not known: that one is no step.
	if (!m_cursor_seen) m_raw.mouse_prev = pos;
	m_cursor_seen = true;
	m_raw.mouse_pos = pos;
	m_raw.mouse_dir = m_raw.mouse_prev - m_raw.mouse_pos;
}
