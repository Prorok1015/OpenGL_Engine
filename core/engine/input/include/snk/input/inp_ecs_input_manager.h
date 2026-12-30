#pragma once
#include <snk/common/common.h>
#include <snk/ecs/ecs_system_interface.hpp>
#include <snk/input/inp_input_manager_base.h>
#include <snk/core_input/inp_input_event.hpp>
#include <snk/input/inp_events.hpp>
#include <snk/input/inp_text.h>
#include <snk/common/snk_api.h>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <span>
#include <vector>

namespace ecs { class system_factory; }

namespace inp
{
	// The only receiver of window events for the ECS. Keeps the raw state of the devices and knows
	// nothing about contexts or panels: inp::input_router decides which context sees what.
	//
	// A press shorter than a frame reaches the worlds (#1896): the state takes the events in the order they came, at most
	// one change of a button a frame, and no cursor step after a mouse button changed (a click lands where it was made).
	// What has to wait goes to the next frame, so a host ends every frame with reset_frame_deltas().
	class SNK_API ecs_input_manager : public inp::input_manager_base, public ecs::system_interface
	{
	public:
		// Changes of one button that wait at most; a further one is dropped with the last that waits, a press and its release.
		static constexpr std::size_t k_max_pending_changes = 4;

		ecs_input_manager() : inp::input_manager_base("ecs") {}

		virtual bool on_handle_event(wnd::handle win, const inp::input_event& evt) override;
		// The release events of a window that lost focus never arrive: let go of every button.
		virtual void on_focus_lost(wnd::handle) override;

		// Raw state. `mouse_prev` is where the cursor was when the frame began and `mouse_dir` the frame's whole step in
		// pixels (previous - current); the router scales it per binding.
		const inp::input_state& raw() const { return m_raw; }
		// What was typed since the end of the last frame, in the order it came.
		std::span<const inp::text_event> text() const { return m_text; }
		// The state of the device now, set by a host that polls one, after its dead zone.
		void set_gamepad(const inp::gamepad_state& state, float press_threshold = inp::gamepad_config{}.press_threshold)
		{
			m_raw.gamepad = state;
			m_raw.gamepad_press_threshold = press_threshold;
		}
		// Whether a window lost the focus since the end of the last frame.
		bool focus_lost() const { return m_focus_lost; }
		// The cursor jumped by itself (it was captured or let go): where it is next is no step.
		void forget_cursor() { m_cursor_seen = false; m_raw.mouse_dir = glm::vec2{}; }
		// What Ctrl+V takes, set by a host that has a window: the text then comes as typed characters (a recording and a
		// replay never read the clipboard themselves).
		void set_clipboard_reader(std::function<std::string()> reader) { m_clipboard = std::move(reader); }
		void set_clipboard_writer(std::function<void(std::string_view)> writer) { m_copy = std::move(writer); }
		void copy(std::string_view text) const { if (m_copy) m_copy(text); }

		// The router writes `inp::input_state` into every context before the update stage; the
		// system exists because descs reference it by name and only keeps the state in the ctx.
		void update_input_state_system(inp::input_state&) {}

		// The end of a frame: its scroll and cursor step are over, and what waited is applied as far as the next frame takes it.
		void reset_frame_deltas();
	private:
		struct pending_event
		{
			enum class kind : std::uint8_t { key, button, cursor, scroll };
			kind what = kind::cursor;
			std::uint16_t index = 0;
			bool down = false;
			glm::vec2 value{};
		};

		void queue_change(pending_event::kind what, std::uint16_t index, bool down);
		void queue_motion(pending_event::kind what, glm::vec2 value);
		void merge_at(std::size_t at);
		void apply_pending();
		void apply_cursor(glm::vec2 pos);
		void type(char32_t codepoint);
		void edit_key(inp::KEYBOARD_BUTTONS key);
		void paste();
		void hold_modifier(inp::KEYBOARD_BUTTONS key, bool down);

		inp::input_state m_raw;
		bool m_cursor_seen = false;
		bool m_focus_lost = false;
		std::vector<pending_event> m_pending;
		std::bitset<(std::underlying_type_t<inp::KEYBOARD_BUTTONS>)inp::KEYBOARD_BUTTONS::COUNT> m_keys_changed;
		std::bitset<(std::underlying_type_t<inp::MOUSE_BUTTONS>)inp::MOUSE_BUTTONS::COUNT> m_buttons_changed;
		std::vector<inp::text_event> m_text;
		std::size_t m_text_bytes = 0;
		// As the events came, not as m_raw takes them: a key typed with Shift has it though the state is a frame behind.
		std::bitset<6> m_modifiers;
		std::function<std::string()> m_clipboard;
		std::function<void(std::string_view)> m_copy;
	};

	// Registers "inp::update_input_state" (phase `input`) for the given manager instance, and "inp::update_actions"
	// (inp_action_state.h) after it.
	SNK_API void register_ecs_input_system(ecs::system_factory& factory, std::shared_ptr<ecs_input_manager> manager);
}
