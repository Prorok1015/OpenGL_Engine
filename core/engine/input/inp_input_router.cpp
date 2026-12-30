#include <snk/input/inp_input_router.h>
#include <algorithm>
#include <cstddef>
#include <snk/common/engine_assert.h>
#include <snk/common/logger/engine_log.h>
#include <string_view>
#include <vector>

namespace
{
	bool contains(const glm::ivec4& rect, glm::vec2 pos)
	{
		return pos.x >= rect.x && pos.x <= rect.z && pos.y >= rect.y && pos.y <= rect.w;
	}

	// Without a bound rect the view is the window.
	inp::routed_input full_state(const inp::input_state& raw, const glm::ivec4* rect, glm::ivec2 window)
	{
		inp::routed_input out{ raw, true };
		out.state.mouse_dir = glm::vec2{ 0.f };
		const glm::vec2 half_size = (rect ? glm::vec2{ rect->z - rect->x, rect->w - rect->y } : glm::vec2{ window }) * 0.5f;
		if (half_size.x > 0.f && half_size.y > 0.f) {
			out.state.mouse_dir = raw.mouse_dir / half_size;
		}
		return out;
	}
}

inp::input_router::input_router(std::shared_ptr<const ecs_input_manager> source)
	: m_source(std::move(source))
	, m_self(std::make_shared<input_router*>(this))
{
	ASSERT_MSG(m_source, "input_router needs the input source");
}

inp::input_router::~input_router()
{
	*m_self = nullptr;
}

void inp::input_router::remove_owner(layer_owner owner)
{
	for (auto& [set, stack] : m_stacks) {
		stack.remove_owner(owner);
	}
	for (auto& [set, queue] : m_commands) {
		std::erase_if(queue, [owner](const stack_command& command) { return command.source == owner; });
	}
}

void inp::input_router::bind(input_target target, const glm::ivec4& rect)
{
	m_bindings.push_back(binding{ std::move(target), rect });
}

void inp::input_router::bind_game_view(input_target target, const glm::ivec4& rect)
{
	m_bindings.push_back(binding{ std::move(target), rect, true });
}

std::optional<inp::input_router::game_view> inp::input_router::game_view_of(std::string_view set) const
{
	if (const display_hold* held = held_display(set)) return game_view{ held->view };
	if (const substituted_input* substitute = substitute_of(set)) {
		switch (substitute->feed.from) {
		case input_feed::source::none: return std::nullopt;
		case input_feed::source::window: return game_view{};
		case input_feed::source::binding: break;
		}
		return substitute->feed.game_view ? std::optional{ game_view{ substitute->feed.rect } } : std::nullopt;
	}
	const glm::vec2 cursor = m_source->raw().mouse_pos;
	for (auto it = m_bindings.rbegin(); it != m_bindings.rend(); ++it) {
		if (!contains(it->rect, cursor)) continue;
		if (!it->game_view || it->target.set != set) return std::nullopt;
		return game_view{ it->rect };
	}
	if (!m_default || m_default->set != set) return std::nullopt;
	return game_view{};
}

const inp::input_state& inp::input_router::raw_state(std::string_view set) const
{
	const substituted_input* substitute = substitute_of(set);
	return substitute ? substitute->state : m_source->raw();
}

const inp::input_state& inp::input_router::shared_raw_state() const
{
	return m_substitute ? m_substitute->state : m_source->raw();
}

void inp::input_router::copy(std::string_view set, std::string_view text)
{
	if (!replaying(set)) m_source->copy(text);
}

const inp::input_router::binding* inp::input_router::binding_under(glm::vec2 cursor) const
{
	for (auto it = m_bindings.rbegin(); it != m_bindings.rend(); ++it) {
		if (m_cursor_held ? it->game_view : contains(it->rect, cursor)) return &*it;
	}
	return nullptr;
}

bool inp::input_router::replaying(std::string_view set) const
{
	const substituted_input* substitute = substitute_of(set);
	return substitute && substitute->replayed;
}

bool inp::input_router::cursor_held(std::string_view set) const
{
	const substituted_input* substitute = substitute_of(set);
	return substitute && substitute->replayed ? substitute->cursor_held : m_cursor_held;
}

void inp::input_router::update_cursor()
{
	if (std::exchange(m_cursor_updated, true)) return;
	const inp::input_state& raw = m_source->raw();
	const bool left = raw.mouse[static_cast<std::size_t>(core::inp::MOUSE_BUTTONS::LEFT)];
	const bool escape = raw.keyboard[static_cast<std::size_t>(core::inp::KEYBOARD_BUTTONS::ESCAPE)];
	const binding* under = binding_under(raw.mouse_pos);
	// Over the game: its view, or the window where no panel binds.
	const bool over_game = under ? under->game_view : m_default.has_value();
	bool taken_again = false;
	if (!m_cursor_asked) {
		m_cursor_let_go = false;
	} else if ((escape && !m_escape_held_before) || m_source->focus_lost()) {
		m_cursor_let_go = true;
	} else if (m_cursor_let_go && left && !m_left_was_down && over_game && !m_cursor_over_ui) {
		// A click a button of the UI takes stays the button's.
		m_cursor_let_go = false;
		taken_again = true;
	}
	m_swallow_click = left && (m_swallow_click || taken_again);
	m_left_was_down = left;
	m_escape_held_before = escape;
	const bool held = m_cursor_asked && m_cursor_allowed && !m_cursor_let_go && (m_cursor_held || over_game);
	if (held == m_cursor_held) return;
	m_cursor_held = held;
	if (m_cursor_listener) m_cursor_listener(held);
}

void inp::input_router::note_cursor(bool asked, bool allowed, bool over_ui)
{
	m_cursor_asked = asked;
	m_cursor_allowed = allowed;
	m_cursor_over_ui = over_ui;
	m_cursor_updated = false;
}

std::span<const inp::text_event> inp::input_router::text_of(std::string_view set) const
{
	if (const substituted_input* substitute = substitute_of(set)) return substitute->text;
	return m_source->text();
}

inp::input_feed inp::input_router::feed_of(std::string_view set) const
{
	if (const substituted_input* substitute = substitute_of(set)) return substitute->feed;
	const glm::vec2 cursor = m_source->raw().mouse_pos;
	if (const binding* under = binding_under(cursor)) {
		if (under->target.set != set) return {};
		return { input_feed::source::binding, under->target.context, under->rect, under->game_view };
	}
	if (!m_default || m_default->set != set) return {};
	return { .from = input_feed::source::window, .context = m_default->context };
}

void inp::input_router::clear_holds(std::string_view set)
{
	if (const auto it = m_holds.find(set); it != m_holds.end()) m_holds.erase(it);
	if (const auto it = m_display_holds.find(set); it != m_display_holds.end()) m_display_holds.erase(it);
}

void inp::input_router::clear_bindings()
{
	m_bindings.clear();
}

const std::vector<inp::layer_reach>* inp::input_router::last_layers(std::string_view set) const
{
	const auto it = m_last_layers.find(set);
	return it == m_last_layers.end() ? nullptr : &it->second;
}

void inp::input_router::set_last_layers(std::string_view set, std::vector<layer_reach> layers)
{
	m_last_layers.insert_or_assign(std::string{ set }, std::move(layers));
}

void inp::input_router::forget_set(std::string_view set)
{
	std::erase_if(m_bindings, [set](const binding& b) { return b.target.set == set; });
	if (const auto it = m_holds.find(set); it != m_holds.end()) {
		m_holds.erase(it);
	}
	if (const auto it = m_stacks.find(set); it != m_stacks.end()) {
		m_stacks.erase(it);
	}
	if (const auto it = m_last_layers.find(set); it != m_last_layers.end()) {
		m_last_layers.erase(it);
	}
	if (const auto it = m_display_holds.find(set); it != m_display_holds.end()) {
		m_display_holds.erase(it);
	}
	if (const auto it = m_commands.find(set); it != m_commands.end()) {
		m_commands.erase(it);
	}
	if (const auto it = m_injected.find(set); it != m_injected.end()) {
		m_injected.erase(it);
	}
	if (const auto it = m_warned.find(set); it != m_warned.end()) {
		m_warned.erase(it);
	}
}

void inp::input_router::queue_command(std::string_view set, stack_command command)
{
	const auto it = m_commands.find(set);
	auto& queue = it != m_commands.end() ? it->second : m_commands.emplace(std::string{ set }, std::vector<stack_command>{}).first->second;
	if (queue.size() >= command_limit) {
		if (warn_once(set, "#command-full")) {
			egLOG_WARN("input", "set '{}': {} input stack commands are waiting and the set does not take them (Pause or a burst of more than {} in a frame); the new ones are dropped", set, command_limit, command_limit);
		}
		return;
	}
	queue.push_back(std::move(command));
}

std::vector<inp::stack_command> inp::input_router::take_commands(std::string_view set)
{
	const auto it = m_commands.find(set);
	if (it == m_commands.end()) return {};
	std::vector<stack_command> taken = std::move(it->second);
	m_commands.erase(it);
	return taken;
}

std::vector<inp::input_router::dropped_injection> inp::input_router::drop_commands_except(const std::vector<std::string>& sets)
{
	std::vector<dropped_injection> dropped;
	for (auto it = m_commands.begin(); it != m_commands.end();) {
		if (std::ranges::find(sets, it->first) != sets.end()) {
			++it;
			continue;
		}
		dropped.push_back({ it->first, it->second.size() });
		it = m_commands.erase(it);
	}
	return dropped;
}

void inp::input_router::forget_commands(std::string_view set)
{
	if (const auto it = m_commands.find(set); it != m_commands.end()) {
		m_commands.erase(it);
	}
}

void inp::input_router::inject(const input_target& target, std::string action, action_edge edge)
{
	if (target.context.empty()) {
		egLOG_WARN("input", "inject '{}' into set '{}' names no world, dropped", action, target.set);
		return;
	}
	auto& queue = m_injected[target.set];
	if (queue.size() >= injection_limit) {
		if (warn_once(target.set, "#inject-full")) {
			egLOG_WARN("input", "set '{}': {} injected edges are waiting and the set does not take them (Pause, a frozen Step); the new ones are dropped", target.set, injection_limit);
		}
		return;
	}
	queue.push_back(queued_injection{ target.context, std::move(action), edge });
}

std::span<const inp::input_router::queued_injection> inp::input_router::injected(std::string_view set) const
{
	const auto it = m_injected.find(set);
	return it == m_injected.end() ? std::span<const queued_injection>{} : std::span<const queued_injection>{ it->second };
}

void inp::input_router::truncate_injected(std::string_view set, std::size_t count)
{
	const auto it = m_injected.find(set);
	if (it == m_injected.end() || it->second.size() <= count) return;
	it->second.erase(it->second.begin() + static_cast<std::ptrdiff_t>(count), it->second.end());
	if (it->second.empty()) m_injected.erase(it);
}

std::vector<inp::input_router::queued_injection> inp::input_router::take_injected(std::string_view set)
{
	const auto it = m_injected.find(set);
	if (it == m_injected.end()) return {};
	std::vector<queued_injection> taken = std::move(it->second);
	m_injected.erase(it);
	return taken;
}

inp::input_stack& inp::input_router::stack(std::string_view set)
{
	const auto it = m_stacks.find(set);
	return it != m_stacks.end() ? it->second : m_stacks.emplace(std::string{ set }, input_stack{}).first->second;
}

inp::input_state inp::input_router::neutral(const inp::input_state& raw)
{
	inp::input_state state;
	state.mouse_pos = raw.mouse_pos;
	state.mouse_prev = raw.mouse_pos;
	return state;
}

inp::routed_input inp::input_router::route(std::string_view set, std::string_view context) const
{
	if (const substituted_input* substitute = substitute_of(set)) {
		const input_feed& feed = substitute->feed;
		if (feed.from == input_feed::source::none || (!feed.context.empty() && feed.context != context)) {
			return { neutral(substitute->state), false };
		}
		return full_state(substitute->state, feed.from == input_feed::source::binding ? &feed.rect : nullptr, m_window_size);
	}

	const inp::input_state& raw = m_source->raw();

	const input_target* winner = nullptr;
	const glm::ivec4* rect = nullptr;
	if (const binding* under = binding_under(raw.mouse_pos)) {
		winner = &under->target;
		rect = &under->rect;
	}
	if (!winner && m_default) {
		winner = &*m_default;
	}

	if (!winner || !winner->matches(set, context)) {
		return { neutral(raw), false };
	}

	return full_state(raw, rect, m_window_size);
}

std::vector<inp::input_router::dropped_injection> inp::input_router::drop_injected_except(const std::vector<std::string>& sets)
{
	std::vector<dropped_injection> dropped;
	for (auto it = m_injected.begin(); it != m_injected.end();) {
		if (std::ranges::find(sets, it->first) != sets.end()) {
			++it;
			continue;
		}
		dropped.push_back({ it->first, it->second.size() });
		it = m_injected.erase(it);
	}
	return dropped;
}

void inp::input_router::forget_injected(std::string_view set)
{
	if (const auto it = m_injected.find(set); it != m_injected.end()) {
		m_injected.erase(it);
	}
}

bool inp::input_router::warn_once(std::string_view set, std::string key)
{
	const auto it = m_warned.find(set);
	auto& keys = it != m_warned.end() ? it->second : m_warned.emplace(std::string{ set }, std::set<std::string>{}).first->second;
	return keys.insert(std::move(key)).second;
}
