#include "edt_json_change.h"
#include <algorithm>
#include <cmath>
#include <span>
#include <utility>

namespace
{
	namespace json = boost::json;
	constexpr std::string_view k_guid = "__guid";

	// Equal as written: the same kinds, and the keys of an object in the same order.
	bool same(const json::value& a, const json::value& b)
	{
		if (a.kind() != b.kind()) return false;
		// -0.0 == 0.0, but they are written differently.
		if (a.is_double()) return a.get_double() == b.get_double() && std::signbit(a.get_double()) == std::signbit(b.get_double());
		if (const json::array* items = a.if_array()) {
			return std::ranges::equal(*items, b.get_array(), same);
		}
		if (const json::object* object = a.if_object()) {
			return std::ranges::equal(*object, b.get_object(), [](const json::key_value_pair& x, const json::key_value_pair& y) {
				return x.key() == y.key() && same(x.value(), y.value());
			});
		}
		return a == b;
	}

	bool holds_no_containers(const json::array& items)
	{
		return std::ranges::none_of(items, [](const json::value& item) { return item.is_object() || item.is_array(); });
	}

	std::size_t scalars_in(const json::value& value)
	{
		std::size_t out = 0;
		if (const json::array* items = value.if_array()) {
			for (const json::value& item : *items) out += scalars_in(item);
		} else if (const json::object* object = value.if_object()) {
			for (const auto& entry : *object) out += scalars_in(entry.value());
		} else {
			return 1;
		}
		return out;
	}

	std::vector<std::string> keys_of(const json::object& object, bool root)
	{
		std::vector<std::string> out;
		out.reserve(object.size());
		for (const auto& entry : object) {
			if (!root || entry.key() != k_guid) out.emplace_back(entry.key());
		}
		return out;
	}
}

edt::json_change edt::json_change::between(const json::object& before, const json::object& after)
{
	json_change out;
	std::vector<token> path;
	out.collect(path, before, after);
	out.m_lengths = {};
	return out;
}

edt::json_change::step& edt::json_change::add_step(const std::vector<token>& path)
{
	step& added = m_steps.emplace_back();
	// Not a copy of the vector: GCC 15 with TSan takes its strings for uninitialized (#2010).
	added.path.assign(path.begin(), path.end());
	added.lengths = m_lengths;
	return added;
}

void edt::json_change::collect(std::vector<token>& path, const json::object& before, const json::object& after)
{
	const bool root = path.empty();
	keys_step keys{ keys_of(before, root), keys_of(after, root), {} };
	if (keys.before != keys.after) {
		for (const std::string& key : keys.before) {
			if (!after.contains(key)) keys.members.push_back({ key, before.at(key), std::nullopt });
		}
		for (const std::string& key : keys.after) {
			if (!before.contains(key)) keys.members.push_back({ key, std::nullopt, after.at(key) });
		}
		add_step(path).change = std::move(keys);
	}
	for (const auto& entry : after) {
		if (root && entry.key() == k_guid) continue;
		const json::value* old = before.if_contains(entry.key());
		if (!old) continue;
		path.emplace_back(std::string(entry.key()));
		collect(path, *old, entry.value());
		path.pop_back();
	}
}

void edt::json_change::add_stretches(const std::vector<token>& path, const json::array& was, const json::array& now)
{
	// A step costs its path: changes closer than this share one.
	constexpr std::size_t k_join_within = 6;
	for (std::size_t first = 0; first < was.size(); ++first) {
		if (same(was[first], now[first])) continue;
		std::size_t last = first;
		for (std::size_t i = first + 1; i < was.size() && i - last <= k_join_within; ++i) {
			if (!same(was[i], now[i])) last = i;
		}
		splice_step splice{ first, was.size(), now.size(), {}, {} };
		splice.before.reserve(last + 1 - first);
		splice.after.reserve(last + 1 - first);
		for (std::size_t i = first; i <= last; ++i) {
			splice.before.push_back(was[i]);
			splice.after.push_back(now[i]);
		}
		add_step(path).change = std::move(splice);
		first = last;
	}
}

void edt::json_change::collect(std::vector<token>& path, const json::value& before, const json::value& after)
{
	if (before.is_object() && after.is_object()) {
		collect(path, before.get_object(), after.get_object());
		return;
	}
	if (before.is_array() && after.is_array()) {
		const json::array& was = before.get_array();
		const json::array& now = after.get_array();
		// Containers of an array of one length are walked: a clip whose every track moved a key would be kept whole, twice.
		if (was.size() == now.size() && !(holds_no_containers(was) && holds_no_containers(now))) {
			for (std::size_t i = 0; i < was.size(); ++i) {
				path.emplace_back(i);
				m_lengths.push_back(was.size());
				collect(path, was[i], now[i]);
				m_lengths.pop_back();
				path.pop_back();
			}
			return;
		}
		if (was.size() == now.size()) {
			add_stretches(path, was, now);
			return;
		}
		// Else what lies between the head and the tail both sides have.
		const std::size_t shorter = std::min(was.size(), now.size());
		std::size_t head = 0;
		while (head < shorter && same(was[head], now[head])) ++head;
		std::size_t tail = 0;
		while (tail < shorter - head && same(was[was.size() - 1 - tail], now[now.size() - 1 - tail])) ++tail;
		splice_step splice{ head, was.size(), now.size(), {}, {} };
		splice.before.reserve(was.size() - tail - head);
		splice.after.reserve(now.size() - tail - head);
		for (std::size_t i = head; i < was.size() - tail; ++i) splice.before.push_back(was[i]);
		for (std::size_t i = head; i < now.size() - tail; ++i) splice.after.push_back(now[i]);
		add_step(path).change = std::move(splice);
		return;
	}
	if (!same(before, after)) add_step(path).change = value_step{ before, after };
}

namespace
{
	// The value at `path`; null: not there.
	template<typename Value, typename Path>
	Value* walk(Value& from, const Path& path)
	{
		Value* at = &from;
		for (const auto& token : path) {
			if (const std::string* key = std::get_if<std::string>(&token)) {
				auto* object = at->if_object();
				at = object ? object->if_contains(*key) : nullptr;
			} else {
				auto* items = at->if_array();
				const std::size_t index = std::get<std::size_t>(token);
				at = items && index < items->size() ? &(*items)[index] : nullptr;
			}
			if (!at) return nullptr;
		}
		return at;
	}

	template<typename Members>
	json::object with_keys(json::object& object, const std::vector<std::string>& from, const std::vector<std::string>& to,
		const Members& members, bool forward)
	{
		std::vector<std::pair<std::string, json::value>> entries;
		entries.reserve(to.size() + 1);
		for (const std::string& key : to) {
			if (json::value* kept = object.if_contains(key)) {
				entries.emplace_back(key, std::move(*kept));
				continue;
			}
			// Not there and not of this change: someone else removed it, it stays removed.
			const auto it = std::ranges::find(members, key, &std::ranges::range_value_t<Members>::key);
			if (it == members.end()) continue;
			if (const std::optional<json::value>& held = forward ? it->after : it->before) entries.emplace_back(key, *held);
		}
		// A key neither side knows (the root's __guid, someone else's addition) keeps its place.
		std::size_t place = 0;
		for (auto& entry : object) {
			const std::string_view key = entry.key();
			if (std::ranges::find(from, key) == from.end() && std::ranges::find(to, key) == to.end()) {
				const std::size_t at = std::min(place, entries.size());
				entries.emplace(entries.begin() + static_cast<std::ptrdiff_t>(at), std::string(key), std::move(entry.value()));
			}
			++place;
		}
		json::object out(object.storage());
		out.reserve(entries.size());
		for (auto& [key, value] : entries) out.emplace(key, std::move(value));
		return out;
	}
}

std::size_t edt::json_change::held_values() const
{
	std::size_t out = 0;
	for (const step& step : m_steps) {
		if (const value_step* replaced = std::get_if<value_step>(&step.change)) {
			out += scalars_in(replaced->before) + scalars_in(replaced->after);
		} else if (const splice_step* splice = std::get_if<splice_step>(&step.change)) {
			for (const json::value& item : splice->before) out += scalars_in(item);
			for (const json::value& item : splice->after) out += scalars_in(item);
		} else {
			for (const member& member : std::get<keys_step>(step.change).members) {
				if (member.before) out += scalars_in(*member.before);
				if (member.after) out += scalars_in(*member.after);
			}
		}
	}
	return out;
}

bool edt::json_change::apply(json::object& value, bool forward) const
{
	json::value root(std::move(value));
	const bool ok = std::ranges::all_of(m_steps, [&](const step& step) { return apply_step(root, step, forward); });
	value = std::move(root.get_object());
	return ok;
}

bool edt::json_change::apply_step(json::value& root, const step& step, bool forward)
{
	json::value* at = walk(root, step.path);
	if (!at) return false;
	if (const value_step* replaced = std::get_if<value_step>(&step.change)) {
		*at = forward ? replaced->after : replaced->before;
	} else if (const splice_step* splice = std::get_if<splice_step>(&step.change)) {
		json::array* items = at->if_array();
		const json::array& out = forward ? splice->before : splice->after;
		const json::array& in = forward ? splice->after : splice->before;
		if (!items || splice->start + out.size() > items->size()) return false;
		const auto first = items->begin() + static_cast<std::ptrdiff_t>(splice->start);
		items->erase(first, first + static_cast<std::ptrdiff_t>(out.size()));
		items->insert(items->begin() + static_cast<std::ptrdiff_t>(splice->start), in.begin(), in.end());
	} else {
		const keys_step& keys = std::get<keys_step>(step.change);
		json::object* object = at->if_object();
		if (!object) return false;
		*object = with_keys(*object, forward ? keys.before : keys.after, forward ? keys.after : keys.before, keys.members, forward);
	}
	return true;
}

std::vector<bool> edt::json_change::apply_held(json::object& value, bool forward, const std::vector<bool>* only) const
{
	std::vector<bool> applied(m_steps.size(), false);
	json::value root(std::move(value));
	for (std::size_t i = 0; i < m_steps.size(); ++i) {
		if (only && (i >= only->size() || !(*only)[i])) continue;
		applied[i] = step_holds(root.get_object(), m_steps[i], forward) && apply_step(root, m_steps[i], forward);
	}
	value = std::move(root.get_object());
	return applied;
}

bool edt::json_change::holds(const json::object& value, bool forward) const
{
	return std::ranges::all_of(m_steps, [&](const step& step) { return step_holds(value, step, forward); });
}

// What apply(value, !forward) leaves: the state before the edit when forward, after it when not.
bool edt::json_change::step_holds(const json::object& value, const step& step, bool forward)
{
	// Only an object's keys change at the root itself.
	const json::value* at = nullptr;
	if (!step.path.empty()) {
		const std::string* first = std::get_if<std::string>(&step.path.front());
		at = first ? value.if_contains(*first) : nullptr;
		auto length = step.lengths.begin();
		for (std::size_t i = 1; at && i < step.path.size(); ++i) {
			if (const json::array* items = at->if_array(); items && (length == step.lengths.end() || items->size() != *length++)) return false;
			at = walk(*at, std::span(step.path).subspan(i, 1));
		}
		if (!at) return false;
	}
	if (const value_step* replaced = std::get_if<value_step>(&step.change)) {
		if (!same(*at, forward ? replaced->before : replaced->after)) return false;
	} else if (const splice_step* splice = std::get_if<splice_step>(&step.change)) {
		const json::array* items = at->if_array();
		const json::array& held = forward ? splice->before : splice->after;
		if (!items || items->size() != (forward ? splice->size_before : splice->size_after)) return false;
		for (std::size_t i = 0; i < held.size(); ++i) {
			if (!same((*items)[splice->start + i], held[i])) return false;
		}
	} else {
		const keys_step& keys = std::get<keys_step>(step.change);
		const json::object* object = at ? at->if_object() : &value;
		if (!object) return false;
		for (const member& member : keys.members) {
			const std::optional<json::value>& held = forward ? member.before : member.after;
			const json::value* now = object->if_contains(member.key);
			if (held ? !now || !same(*now, *held) : now != nullptr) return false;
		}
	}
	return true;
}
