#pragma once
#include <snk/input/inp_action_state.h>
#include <snk/input/inp_ecs_input_manager.h>
#include <snk/input/inp_events.hpp>
#include <snk/input/inp_input_stack.h>
#include <snk/common/snk_api.h>
#include <glm/glm.hpp>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace inp
{
	// Names the contexts a binding feeds. An empty `context` means every context of the set.
	struct input_target
	{
		std::string set{};
		std::string context{};

		bool matches(std::string_view set_name, std::string_view context_name) const {
			return set == set_name && (context.empty() || context == context_name);
		}
		bool operator==(const input_target&) const = default;
	};

	struct routed_input
	{
		inp::input_state state;
		// Mirrors `inp::input_focus::active` of the context.
		bool focused = false;
	};

	// What gives a set its input this frame: the binding the cursor is over, or the default target.
	struct input_feed
	{
		enum class source : std::uint8_t
		{
			none,
			// The default target: the whole window.
			window,
			binding,
		};

		source from = source::none;
		// The context the target names; empty: every one of the set.
		std::string context{};
		// The rect of the binding.
		glm::ivec4 rect{ 0 };
		bool game_view = false;

		bool operator==(const input_feed&) const = default;
	};

	// Input one set gets instead of the devices and the panels (#567: a recording, and its replay).
	struct substituted_input
	{
		std::string set{};
		inp::input_state state{};
		input_feed feed{};
		// The set stands still this frame: gs::route_input leaves it, what is queued for it included, as it is.
		bool held = false;
		// Who put it in: clear_substitute() takes out only its own.
		const void* owner = nullptr;
		std::vector<inp::text_event> text{};
		// Put in by a replay: `cursor_held` is the recorded run's, and nothing of the host's touches the set.
		bool replayed = false;
		bool cursor_held = false;
	};

	// Decides which context sees the raw input. Panels (or the default target) bind a screen rect to
	// a target; the context whose binding is under the cursor gets the full state, every other
	// context a neutral one. The router knows contexts only by name, so it needs no scene module.
	class SNK_API input_router
	{
	public:
		explicit input_router(std::shared_ptr<const ecs_input_manager> source);
		// The token below points at this object: it is never copied or moved.
		input_router(const input_router&) = delete;
		input_router& operator=(const input_router&) = delete;
		~input_router();

		// Every layer of the owner in every set (memories of fronts included) and the commands it queued: what a module's
		// layers become when the module goes (gs::module_context keeps a cleanup that calls it, INPUT_STACK.md 3.3).
		void remove_owner(layer_owner owner);
		// Empty once the router is destroyed: a holder that may outlive it checks it before calling.
		std::weak_ptr<input_router*> liveness() const { return m_self; }

		// Rect is {x0, y0, x1, y1} in framebuffer pixels, bounds included. Panels bind every frame;
		// bindings live until clear_bindings(). Overlapping rects: the one bound last wins.
		void bind(input_target target, const glm::ivec4& rect);
		// A binding of the image of a game's view: the worlds its set shows by screen displays take input through it too.
		// The default target is such a view.
		void bind_game_view(input_target target, const glm::ivec4& rect);
		struct game_view
		{
			// Where the view is in the window; none: the default target, over the whole window.
			std::optional<glm::ivec4> rect;
		};
		// The game view of `set` the cursor is over; none when another binding or nothing wins it.
		std::optional<game_view> game_view_of(std::string_view set) const;
		// The display a held button keeps the cursor of a world with, until every button is released.
		struct display_hold
		{
			std::string world;
			// The display: the world it is in and its entity.
			std::string holder;
			std::uint32_t entity = 0;
			// The game view the press was on: it stands while the button is held, wherever the cursor goes.
			std::optional<glm::ivec4> view;
			// The display, its world or its cursor went away: the world gets no pointer until the button is released.
			bool lost = false;
		};
		// Whether a button was down at the end of the last gs::route_input: a press is one only when none was.
		bool buttons_were_down() const { return m_buttons_were_down; }
		void set_buttons_were_down(bool down) { m_buttons_were_down = down; }
		// Escape as gs::route_input saw it last, and whether it took a focus away: then nobody sees it until it is let go.
		bool escape_was_down() const { return m_escape_was_down; }
		bool escape_is_eaten() const { return m_escape_eaten; }
		void set_escape(bool down, bool eaten) { m_escape_was_down = down; m_escape_eaten = down && eaten; }
		const display_hold* held_display(std::string_view set) const {
			const auto it = m_display_holds.find(set);
			return it == m_display_holds.end() ? nullptr : &it->second;
		}
		void hold_display(std::string_view set, display_hold hold) { m_display_holds.insert_or_assign(std::string{ set }, std::move(hold)); }
		void clear_bindings();
		std::size_t binding_count() const { return m_bindings.size(); }

		// Used while no explicit binding is under the cursor, with the whole backbuffer as its
		// rect (no size, so the normalized mouse delta stays zero). Without the editor this is the
		// set "level". The editor resets it: there ownership follows the panels.
		void set_default_target(std::optional<input_target> target) { m_default = std::move(target); }
		// The window of the default target: its mouse_dir is in halves of it, as a bound view's is in halves of the view.
		void set_window_size(glm::ivec2 size) { m_window_size = size; }
		const std::optional<input_target>& default_target() const { return m_default; }

		routed_input route(std::string_view set, std::string_view context) const;

		// The unrouted state the router hands out.
		const inp::input_state& raw_state() const { return m_source->raw(); }
		// What `set` is routed by: the substituted state when it has one.
		const inp::input_state& raw_state(std::string_view set) const;
		// The state the keys and buttons all the sets share are judged by: the substituted one while there is one.
		const inp::input_state& shared_raw_state() const;

		input_feed feed_of(std::string_view set) const;
		// What was typed for `set` this frame: the substituted text when it has a substitute.
		std::span<const inp::text_event> text_of(std::string_view set) const;
		// The host (the editor) says when its own UI takes what is typed: no world gets text then.
		void set_host_typing(std::function<bool()> typing) { m_host_typing = std::move(typing); }
		// To the host's clipboard; a replayed set writes none.
		void copy(std::string_view set, std::string_view text);
		// The capture of the cursor (cursor_request). Once a frame, before the routing and before a recorder reads it, from
		// what the last routing told and the input now; a second call in the same frame does nothing.
		void update_cursor();
		// Told by the routing for the next frame: whether a playing world asks for the cursor, whether the game may take it,
		// and whether a UI lies under it.
		void note_cursor(bool asked, bool allowed, bool over_ui);
		// The host lost the cursor by itself (a browser leaves its pointer lock): a click in the game takes it again.
		void host_lost_cursor() { m_cursor_let_go = true; }
		bool cursor_held() const { return m_cursor_held; }
		bool cursor_let_go() const { return m_cursor_let_go; }
		// As the routing of `set` sees it: the recorded one while it replays.
		bool cursor_held(std::string_view set) const;
		// The click that took the cursor again is no world's, until the button is up.
		bool swallows_click() const { return m_swallow_click; }
		bool replaying(std::string_view set) const;
		// Told when the cursor is taken or let go: a host keeps its own UI off a captured mouse.
		void set_cursor_listener(std::function<void(bool)> listener) { m_cursor_listener = std::move(listener); }
		bool host_types() const { return m_host_typing && m_host_typing(); }
		// Until the next call or clear_substitute() of its owner; one set at a time.
		void substitute(substituted_input input) { m_substitute = std::move(input); }
		void clear_substitute(const void* owner) { if (m_substitute && m_substitute->owner == owner) m_substitute.reset(); }
		const substituted_input* substitute_of(std::string_view set) const { return m_substitute && m_substitute->set == set ? &*m_substitute : nullptr; }

		// The mouse capture of a pressed button, kept per set until every button is released.
		// `captured` is false when the press landed on no capture region; `owner` is the context
		// that region belongs to otherwise. Written by gs::route_input, which owns the layer rules.
		struct mouse_hold
		{
			bool active = false;
			bool captured = false;
			input_target owner;
			// The layer of `owner` that took the press.
			std::string layer{};
		};
		mouse_hold hold(std::string_view set) const {
			const auto it = m_holds.find(set);
			return it == m_holds.end() ? mouse_hold{} : it->second;
		}
		void set_hold(std::string_view set, mouse_hold hold) { m_holds.insert_or_assign(std::string{ set }, std::move(hold)); }
		void clear_holds() { m_holds.clear(); m_display_holds.clear(); }
		void clear_holds(std::string_view set);
		// The layers of a set (INPUT_STACK.md); gs::route_input keeps the base layer of every world in it.
		input_stack& stack(std::string_view set);
		// The live layers of the set's last gs::route_input, top first, with what reached each (MCP's input.actions); null
		// before the set's first frame.
		const std::vector<layer_reach>* last_layers(std::string_view set) const;
		void set_last_layers(std::string_view set, std::vector<layer_reach> layers);
		std::size_t hold_count() const { return m_holds.size(); }
		// The set went away (Play stopped): its bindings, its mouse hold and its stack are dropped, the default target stays.
		void forget_set(std::string_view set);

		// What a queue of a set that is not there lost: the set and how many entries.
		struct dropped_injection
		{
			std::string set;
			std::size_t edges = 0;
		};

		// A change of the stack of a set from outside the worlds (gs::module_context::input_stack, the editor). It waits for the
		// next gs::route_input, which applies it after the commands of the systems (INPUT_STACK.md 3.3); while the set is in
		// Pause it keeps waiting. Main thread only.
		// A set keeps at most `command_limit` commands: a Pause must not collect what code asks for every frame to apply it all when
		// the set runs again. Past it the new commands are dropped (warned about once per session of the set).
		static constexpr std::size_t command_limit = 256;
		void queue_command(std::string_view set, stack_command command);
		// The commands queued for the set, in call order; the queue is emptied.
		std::vector<stack_command> take_commands(std::string_view set);
		// The queues of commands of sets that are not in `sets` (a handle kept from an earlier session, a typo) are dropped; the
		// sets that lost some and how many commands.
		std::vector<dropped_injection> drop_commands_except(const std::vector<std::string>& sets);
		// A set that starts afresh (Play) gets none of the commands queued before it.
		void forget_commands(std::string_view set);
		// An edge of a game action that does not come from the keyboard (an on-screen button, an AI, a replay; INPUT_STACK.md 7,
		// M12) for the world `target` names. It waits for the next gs::route_input, which hands it to the world as an
		// inp::action_injection; the layers play no part, the source has chosen the world. For game code and the engine,
		// main thread only. An edge for a world that is not there then, one that reads no actions or an action its map does
		// not have is warned about and dropped.
		struct queued_injection
		{
			std::string world;
			std::string action;
			action_edge edge = action_edge::pressed;
		};
		// A set keeps at most `injection_limit` edges: a Pause or a long frozen Step must not collect what code injects every frame
		// to fire it all when the set runs again. Past it the new edges are dropped (warned about once per session of the set).
		static constexpr std::size_t injection_limit = 256;
		void inject(const input_target& target, std::string action, action_edge edge);
		// The edges waiting for the set, in the order they came.
		std::span<const queued_injection> injected(std::string_view set) const;
		// Drops the edges after the first `count`.
		void truncate_injected(std::string_view set, std::size_t count);
		// Every edge queued for the worlds of the set, in the order they came; the queue is emptied.
		std::vector<queued_injection> take_injected(std::string_view set);
		// The queues of sets that are not in `sets` (a typo, a set that is not started yet) are dropped; what was dropped, per set.
		std::vector<dropped_injection> drop_injected_except(const std::vector<std::string>& sets);
		// A set that starts afresh (Play) gets none of the edges queued before it.
		void forget_injected(std::string_view set);
		// True the first time `key` is asked for in the set, until the set is forgotten: a warning of one session of the set is
		// said again in the next.
		bool warn_once(std::string_view set, std::string key);

		// Buttons released, deltas zero, the cursor where it last was.
		static inp::input_state neutral(const inp::input_state& raw);

	private:
		struct binding
		{
			input_target target;
			glm::ivec4 rect;
			bool game_view = false;
		};

		std::shared_ptr<const ecs_input_manager> m_source;
		std::vector<binding> m_bindings;
		std::optional<input_target> m_default;
		std::map<std::string, mouse_hold, std::less<>> m_holds;
		std::map<std::string, input_stack, std::less<>> m_stacks;
		std::map<std::string, std::vector<stack_command>, std::less<>> m_commands;
		std::map<std::string, std::vector<queued_injection>, std::less<>> m_injected;
		std::map<std::string, std::set<std::string>, std::less<>> m_warned;
		std::shared_ptr<input_router*> m_self;
		// Last: input_router is made by the engine, but keep the older members where they were.
		std::map<std::string, std::vector<layer_reach>, std::less<>> m_last_layers;
		std::map<std::string, display_hold, std::less<>> m_display_holds;
		bool m_buttons_were_down = false;
		bool m_escape_was_down = false;
		bool m_escape_eaten = false;
		std::optional<substituted_input> m_substitute;
		std::function<bool()> m_host_typing;
		glm::ivec2 m_window_size{ 0 };
		std::function<void(bool)> m_cursor_listener;
		bool m_cursor_held = false;
		// Escape or the focus let the cursor go: a click in the game takes it again.
		bool m_cursor_let_go = false;
		bool m_left_was_down = false;
		bool m_escape_held_before = false;
		bool m_swallow_click = false;
		bool m_cursor_updated = false;
		bool m_cursor_asked = false;
		bool m_cursor_allowed = false;
		bool m_cursor_over_ui = false;
		// The binding under the cursor; a captured one has no place on the screen and stays with the game view.
		const binding* binding_under(glm::vec2 cursor) const;
	};
}
