#include <snk/input/inp_action_state.h>
#include <snk/common/logger/engine_log.h>
#include <cstdint>
#include <format>

namespace
{
	bool pad_down(const inp::action_binding& binding, const inp::input_state& state, bool was_down)
	{
		const inp::gamepad_state& pad = state.gamepad;
		if (binding.gamepad_button()) return binding.code() < pad.buttons.size() && pad.buttons[binding.code()];
		const auto axis = binding.gamepad_axis();
		if (!axis || *axis >= inp::GAMEPAD_AXES::COUNT) return false;
		const float value = pad.axes[static_cast<std::size_t>(inp::gamepad_axis_id(*axis))] * static_cast<float>(inp::gamepad_axis_direction(*axis));
		const float press = binding.threshold() > 0.f ? binding.threshold() : state.gamepad_press_threshold;
		return value > 0.f && value >= (was_down ? press - inp::gamepad_release_gap : press);
	}

	bool binding_down(const inp::action_binding& binding, const inp::input_state& state, bool was_down)
	{
		const std::size_t index = binding.code();
		switch (binding.kind()) {
		case inp::binding_kind::keyboard: return index < state.keyboard.size() && state.keyboard[index];
		case inp::binding_kind::mouse: return index < state.mouse.size() && state.mouse[index];
		default: return pad_down(binding, state, was_down);
		}
	}

	bool has_bit(std::uint64_t mask, std::size_t i)
	{
		return i < 64 && (mask & (std::uint64_t{ 1 } << i)) != 0;
	}

	bool binding_reached(const inp::action_binding& binding, const inp::action_reach& reach)
	{
		const std::size_t index = binding.code();
		switch (binding.kind()) {
		case inp::binding_kind::keyboard: return index < reach.keys.size() && reach.keys.test(index);
		case inp::binding_kind::mouse: return reach.buttons;
		default: return inp::pad_input(binding) && has_bit(reach.pad, *inp::pad_input(binding));
		}
	}

	bool binding_armed(const inp::action_binding& binding, const inp::action_reach& reach)
	{
		const std::size_t index = binding.code();
		switch (binding.kind()) {
		case inp::binding_kind::keyboard: return index < reach.armed_keys.size() && reach.armed_keys.test(index);
		case inp::binding_kind::mouse: return index < inp::mouse_count && reach.armed_buttons.test(index);
		default: return inp::pad_input(binding) && has_bit(reach.armed_pad, *inp::pad_input(binding));
		}
	}

	struct binding_view
	{
		// Some binding is down and, with a reach, reached a layer of the world that declares the action.
		bool down = false;
		// ...and is armed there (the memory of fronts) and was not down when the map came in.
		bool may_press = false;
		// The bindings (by index) that are down, reached or not.
		std::uint64_t down_bits = 0;
	};

	// Without a reach the keys, buttons and axes alone decide.
	binding_view evaluate(const inp::action& action, const inp::input_state& state, const inp::action_reach* reach,
		std::uint64_t was_down, std::uint64_t suppressed)
	{
		binding_view view;
		view.may_press = reach == nullptr;
		for (std::size_t i = 0; i < action.bindings.size(); ++i) {
			const auto& binding = action.bindings[i];
			if (!binding_down(binding, state, has_bit(was_down, i))) continue;
			if (i < 64) view.down_bits |= std::uint64_t{ 1 } << i;
			if (reach && !binding_reached(binding, *reach)) continue;
			view.down = true;
			if (reach && !has_bit(suppressed, i) && binding_armed(binding, *reach)) view.may_press = true;
		}
		return view;
	}
}

const inp::action_state::slot* inp::action_state::at(action_id id) const
{
	return id < m_slots.size() ? &m_slots[id] : nullptr;
}

inp::action_id inp::action_state::find(std::string_view name) const
{
	return m_map ? m_map->id(name) : invalid_action;
}

bool inp::action_state::held(action_id id) const
{
	const slot* s = at(id);
	return s && s->held;
}

bool inp::action_state::pressed(action_id id) const
{
	const slot* s = at(id);
	return s && s->pressed;
}

bool inp::action_state::released(action_id id) const
{
	const slot* s = at(id);
	return s && s->released;
}

bool inp::action_state::held(std::string_view name) const
{
	return held(find(name));
}

bool inp::action_state::pressed(std::string_view name) const
{
	return pressed(find(name));
}

bool inp::action_state::released(std::string_view name) const
{
	return released(find(name));
}

void inp::action_state::update(const action_map_ref& actions, const input_state& state, const input_bound& bound,
	ecs::event_writer<action_event>* events, fixed_action_state* fixed, const action_input* reached, const action_injection* injected)
{
	const auto emit = [events, fixed](action_id id, action_edge edge) {
		if (events && events->bound()) events->emit(action_event{ id, edge });
		if (fixed) fixed->push(id, edge);
	};

	const bool fresh = actions.map != m_map;
	if (fresh) {
		// A subscriber that saw the press of the old map must also see its release. The fixed steps get theirs from
		// set_map below, after what they were last shown.
		for (action_id id = 0; id < m_slots.size(); ++id) {
			if (m_slots[id].held && events && events->bound()) events->emit(action_event{ id, action_edge::released });
		}
		m_map = actions.map;
		m_slots.assign(m_map ? m_map->size() : 0, slot{});
	}
	if (fixed && fixed->map() != m_map) fixed->set_map(m_map);
	if (!m_map) return;

	const auto list = m_map->actions();
	for (action_id id = 0; id < m_slots.size(); ++id) {
		slot& s = m_slots[id];
		s.pressed = false;
		s.released = false;
		if (!bound.bound && bound.frozen) continue;

		const bool with_reach = reached && !reached->reach.empty();
		binding_view view{ false, true, 0 };
		if (bound.bound) {
			const action_reach none{};
			const action_reach* reach = !with_reach ? nullptr : id < reached->reach.size() ? &reached->reach[id] : &none;
			view = evaluate(list[id], state, reach, s.was_down, s.suppressed);
		}
		s.was_down = view.down_bits;
		const bool down = view.down;
		const bool may_press = view.may_press;
		const std::uint64_t down_bits = view.down_bits;
		// Only a binding that gives the action a press (reached, armed, not suppressed) holds it against an injected release.
		const bool held_by_keys = down && (with_reach ? may_press : s.armed);
		if (fresh) {
			s.suppressed = down_bits;
			s.armed = bound.bound && !down;
		} else {
			if (s.held && !down && !s.injected) {
				s.held = false;
				s.released = true;
				emit(id, action_edge::released);
			} else if (!s.held && down && may_press && (with_reach || s.armed)) {
				s.held = true;
				s.pressed = true;
				emit(id, action_edge::pressed);
			}
			if (!bound.bound) {
				s.armed = false;
			} else if (!down) {
				s.armed = true;
			}
			s.suppressed &= down_bits;
		}
		if (injected) {
			for (const injected_edge& edge : injected->edges) {
				if (edge.action != id) continue;
				if (edge.edge == action_edge::pressed) {
					s.injected = true;
					if (s.held) continue;
					s.held = true;
					s.pressed = true;
					emit(id, action_edge::pressed);
				} else {
					s.injected = false;
					if (!s.held || held_by_keys) continue;
					s.held = false;
					s.released = true;
					emit(id, action_edge::released);
				}
			}
		}
		if (fixed) fixed->set_held(id, s.held);
	}
}

const inp::fixed_action_state::slot* inp::fixed_action_state::at(action_id id) const
{
	return id < m_slots.size() ? &m_slots[id] : nullptr;
}

inp::action_id inp::fixed_action_state::find(std::string_view name) const
{
	return m_map ? m_map->id(name) : invalid_action;
}

bool inp::fixed_action_state::held(action_id id) const
{
	const slot* s = at(id);
	return s && s->held;
}

bool inp::fixed_action_state::pressed(action_id id) const
{
	const slot* s = at(id);
	return s && s->has_step_edge && s->step_edge == action_edge::pressed;
}

bool inp::fixed_action_state::released(action_id id) const
{
	const slot* s = at(id);
	return s && s->has_step_edge && s->step_edge == action_edge::released;
}

bool inp::fixed_action_state::held(std::string_view name) const
{
	return held(find(name));
}

bool inp::fixed_action_state::pressed(std::string_view name) const
{
	return pressed(find(name));
}

bool inp::fixed_action_state::released(std::string_view name) const
{
	return released(find(name));
}

void inp::fixed_action_state::begin_step()
{
	for (slot& s : m_slots) {
		s.has_step_edge = !s.queue.empty();
		if (!s.has_step_edge) continue;
		s.step_edge = s.queue.front();
		s.queue.pop_front();
		s.shown_down = s.step_edge == action_edge::pressed;
	}
}

void inp::fixed_action_state::set_map(std::shared_ptr<const action_map> map)
{
	std::vector<slot> fresh(map ? map->size() : 0);
	for (action_id id = 0; id < m_slots.size(); ++id) {
		if (!m_slots[id].shown_down) continue;
		// The old map may be longer: the slot exists only to hand that released over.
		if (id >= fresh.size()) fresh.resize(static_cast<std::size_t>(id) + 1);
		fresh[id].queue.push_back(action_edge::released);
	}
	m_map = std::move(map);
	m_slots = std::move(fresh);
}

void inp::fixed_action_state::push(action_id id, action_edge edge)
{
	if (id >= m_slots.size()) return;
	slot& s = m_slots[id];
	if (s.queue.size() >= queue_limit) {
		s.queue.pop_front();
		s.queue.pop_front();
		if (!s.warned) {
			s.warned = true;
			egLOG_WARN("input", "action {}: more than {} edges waited for a fixed step, the oldest pairs are dropped",
				m_map && m_map->find(id) ? m_map->find(id)->name : std::string{ "?" }, queue_limit);
		}
	}
	s.queue.push_back(edge);
}

void inp::fixed_action_state::set_held(action_id id, bool held)
{
	if (id < m_slots.size()) m_slots[id].held = held;
}

void inp::update_actions_system(ecs::event_writer<action_event>& events, const input_state& state,
	const input_bound& bound, const action_map_ref& actions, const action_input& reached, const action_injection& injected,
	action_state& out, fixed_action_state& fixed)
{
	out.update(actions, state, bound, &events, &fixed, &reached, &injected);
}

void inp::update_and_trace_actions_system(ecs::event_writer<action_event>& events, const input_state& state,
	const input_bound& bound, const action_map_ref& actions, const action_input& reached, const action_injection& injected,
	action_state& out, fixed_action_state& fixed, action_trace& trace, const ecs::world_bus& bus)
{
	out.update(actions, state, bound, &events, &fixed, &reached, &injected);
	++trace.updates;
	if (trace.map != actions.map) {
		// This frame's edges go to the next delivery; with an old map they include its releases.
		trace.map_since_delivery = bus.deliveries() + (trace.map ? 2 : 1);
		trace.map = actions.map;
		trace.last_edges.clear();
	}
	const std::size_t count = actions.map ? actions.map->size() : 0;
	trace.last_edges.resize(count);
	for (std::size_t id = 0; id < count; ++id) {
		const auto action = static_cast<action_id>(id);
		if (out.pressed(action)) {
			trace.last_edges[id] = action_trace::edge{ trace.updates, action_edge::pressed };
		} else if (out.released(action)) {
			trace.last_edges[id] = action_trace::edge{ trace.updates, action_edge::released };
		}
	}
}

std::string inp::action_event_json(const action_event& event)
{
	return std::format(R"({{"action":{},"edge":"{}"}})", event.action, event.edge == action_edge::pressed ? "pressed" : "released");
}
