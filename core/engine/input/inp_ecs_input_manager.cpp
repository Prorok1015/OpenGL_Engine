#include <snk/input/inp_ecs_input_manager.h>
#include <snk/input/inp_action_state.h>
#include <snk/core_input/inp_keyboard_event.hpp>
#include <snk/input/inp_events.hpp>
#include <snk/ecs/ecs_system.h>
#include <snk/common/logger/engine_log.h>
#include <algorithm>
#include <array>

void inp::register_ecs_input_system(ecs::system_factory& factory, std::shared_ptr<ecs_input_manager> manager)
{
	factory.register_system<&ecs_input_manager::update_input_state_system>("inp::update_input_state",
		{ .phase = ecs::phase::input, .run_in_edit = true }, std::move(manager));
	factory.register_system<&inp::update_and_trace_actions_system>("inp::update_actions",
		{ .phase = ecs::phase::input, .after = { "inp::update_input_state" } });
}

namespace
{
	using inp::KEYBOARD_BUTTONS;

	constexpr std::array k_modifiers{ KEYBOARD_BUTTONS::LEFT_SHIFT, KEYBOARD_BUTTONS::RIGHT_SHIFT, KEYBOARD_BUTTONS::LEFT_CONTROL,
		KEYBOARD_BUTTONS::RIGHT_CONTROL, KEYBOARD_BUTTONS::LEFT_ALT, KEYBOARD_BUTTONS::RIGHT_ALT };

	bool edits_text(KEYBOARD_BUTTONS key)
	{
		switch (key) {
		case KEYBOARD_BUTTONS::ENTER:
		case KEYBOARD_BUTTONS::KP_ENTER:
		case KEYBOARD_BUTTONS::ESCAPE:
		case KEYBOARD_BUTTONS::BACKSPACE:
		case KEYBOARD_BUTTONS::DELETE:
		case KEYBOARD_BUTTONS::LEFT:
		case KEYBOARD_BUTTONS::RIGHT:
		case KEYBOARD_BUTTONS::UP:
		case KEYBOARD_BUTTONS::DOWN:
		case KEYBOARD_BUTTONS::HOME:
		case KEYBOARD_BUTTONS::END: return true;
		default: return false;
		}
	}

	bool is_shortcut(KEYBOARD_BUTTONS key)
	{
		return key == KEYBOARD_BUTTONS::A || key == KEYBOARD_BUTTONS::C || key == KEYBOARD_BUTTONS::V || key == KEYBOARD_BUTTONS::X;
	}

	void append_utf8(std::string& out, char32_t c)
	{
		if (c < 0x80) {
			out += static_cast<char>(c);
		} else if (c < 0x800) {
			out += static_cast<char>(0xC0 | (c >> 6));
			out += static_cast<char>(0x80 | (c & 0x3F));
		} else if (c < 0x10000) {
			out += static_cast<char>(0xE0 | (c >> 12));
			out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
			out += static_cast<char>(0x80 | (c & 0x3F));
		} else {
			out += static_cast<char>(0xF0 | (c >> 18));
			out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
			out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
			out += static_cast<char>(0x80 | (c & 0x3F));
		}
	}
}

void inp::ecs_input_manager::hold_modifier(inp::KEYBOARD_BUTTONS key, bool down)
{
	const auto found = std::ranges::find(k_modifiers, key);
	if (found != k_modifiers.end()) m_modifiers.set(static_cast<std::size_t>(found - k_modifiers.begin()), down);
}

void inp::ecs_input_manager::type(char32_t codepoint)
{
	const bool control = codepoint < 0x20 || (codepoint >= 0x7F && codepoint <= 0x9F);
	const bool no_scalar = (codepoint >= 0xD800 && codepoint <= 0xDFFF) || codepoint > 0x10FFFF;
	if (control || no_scalar || m_text_bytes + 4 > inp::k_max_text_bytes) return;
	if (m_text.empty() || m_text.back().what != inp::text_event::kind::characters) {
		if (m_text.size() >= inp::k_max_text_events) return;
		m_text.emplace_back();
	}
	const std::size_t before = m_text.back().characters.size();
	append_utf8(m_text.back().characters, codepoint);
	m_text_bytes += m_text.back().characters.size() - before;
}

void inp::ecs_input_manager::edit_key(inp::KEYBOARD_BUTTONS key)
{
	const bool shift = m_modifiers.test(0) || m_modifiers.test(1);
	const bool control = m_modifiers.test(2) || m_modifiers.test(3);
	// AltGr comes as Control with Alt and types characters: no shortcut.
	const bool alt = m_modifiers.test(4) || m_modifiers.test(5);
	if (!edits_text(key) && !(control && !alt && is_shortcut(key))) return;
	if (m_text.size() >= inp::k_max_text_events) return;
	const auto modifiers = static_cast<std::uint8_t>((shift ? inp::text_modifier::shift : 0) | (control ? inp::text_modifier::control : 0));
	m_text.push_back({ inp::text_event::kind::key, modifiers, key, {} });
	if (control && key == KEYBOARD_BUTTONS::V) paste();
}

void inp::ecs_input_manager::paste()
{
	if (!m_clipboard) return;
	const std::string pasted = m_clipboard();
	std::size_t at = 0;
	while (at < pasted.size() && m_text_bytes + 4 <= inp::k_max_text_bytes) {
		const auto lead = static_cast<unsigned char>(pasted[at]);
		const std::size_t length = lead < 0x80 ? 1 : (lead >> 5) == 0x6 ? 2 : (lead >> 4) == 0xE ? 3 : (lead >> 3) == 0x1E ? 4 : 0;
		if (length == 0 || at + length > pasted.size()) {
			++at;
			continue;
		}
		char32_t codepoint = length == 1 ? lead : lead & (0x7F >> length);
		std::size_t i = 1;
		for (; i < length && (static_cast<unsigned char>(pasted[at + i]) & 0xC0) == 0x80; ++i) {
			codepoint = (codepoint << 6) | (static_cast<unsigned char>(pasted[at + i]) & 0x3F);
		}
		if (i == length) type(codepoint);
		at += i;
	}
	if (at < pasted.size()) egLOG_WARN("input", "paste cut to {} bytes a frame", inp::k_max_text_bytes);
}

void inp::ecs_input_manager::on_focus_lost(wnd::handle)
{
	m_modifiers.reset();
	m_focus_lost = true;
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
	m_raw.gamepad = {};
}

bool inp::ecs_input_manager::on_handle_event(wnd::handle win, const inp::input_event& evt)
{
	if (const auto* payload = evt.get_payload<core::inp::keyboard_event>()) {
		const bool down = payload->action == core::inp::KEY_ACTION::DOWN;
		hold_modifier(payload->key, down);
		if (down) edit_key(payload->key);
		queue_change(pending_event::kind::key, static_cast<std::uint16_t>(payload->key), down);
	} else if (const auto* payload = evt.get_payload<core::inp::key_repeat_event>()) {
		edit_key(payload->key);
	} else if (const auto* payload = evt.get_payload<core::inp::char_event>()) {
		type(payload->codepoint);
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
	m_focus_lost = false;
	m_raw.scroll = glm::vec2{};
	m_raw.mouse_prev = m_raw.mouse_pos;
	m_raw.mouse_dir = glm::vec2{};
	m_keys_changed.reset();
	m_buttons_changed.reset();
	m_text.clear();
	m_text_bytes = 0;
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
