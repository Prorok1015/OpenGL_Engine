#include "edt_timeline_window_model.h"
#include <snk/desc/desc_describe.h>
#include <snk/desc/desc_float_text.h>
#include <snk/desc/desc_schema_ops.h>
#include <snk/scene/scn_timeline_sample.h>
#include <boost/json/array.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <exception>
#include <format>
#include <iterator>
#include <limits>

namespace json = boost::json;

namespace
{
	std::string group_label(const std::vector<std::string>& target)
	{
		if (target.empty()) return "(owner)";
		std::string out;
		for (const std::string& id : target) {
			if (!out.empty()) out += '/';
			out += id;
		}
		return out;
	}

	bool holds_every_value(const scn::timeline_track& track)
	{
		const std::size_t keys = track.times.size();
		if (keys == 0) return false;
		if (track.type == scn::timeline_value_type::enum_) return track.enums.size() == keys;
		if (track.type == scn::timeline_value_type::tag) return track.tags.size() == keys;
		return track.values.size() == keys * scn::stride_of(track.type);
	}
}

void edt::timeline_window_model::refresh(const json::object& timeline)
{
	m_clip = {};
	std::string unreadable;
	try {
		desc::deserialize(scn::timeline_desc::binding(), &m_clip, timeline);
	} catch (const std::exception& error) {
		// A file of a wrong shape still opens as a data document: the window shows why instead of its tracks.
		m_clip = {};
		unreadable = error.what();
	}
	m_groups.clear();
	for (std::size_t i = 0; i < m_clip.tracks.size(); ++i) {
		const std::string label = group_label(m_clip.tracks[i].target);
		auto found = std::ranges::find(m_groups, label, &group::label);
		if (found == m_groups.end()) found = m_groups.insert(m_groups.end(), group{ label, {} });
		found->tracks.push_back(i);
	}
	const std::vector<scn::timeline_problem> problems = scn::timeline_problems(m_clip);
	m_readable = unreadable.empty();
	m_usable.assign(m_clip.tracks.size(), false);
	// Checked here as well: a problem of the whole file may stop timeline_problems before it reaches a track.
	for (std::size_t i = 0; i < m_clip.tracks.size(); ++i) m_usable[i] = holds_every_value(m_clip.tracks[i]);
	for (const scn::timeline_problem& problem : problems) {
		if (problem.track < m_usable.size()) m_usable[problem.track] = false;
	}
	m_problem = problems.empty() ? std::nullopt : std::optional{ problems.front() };
	if (!unreadable.empty()) m_problem = scn::timeline_problem{ "/", std::move(unreadable) };
	std::erase_if(m_selection, [this](const key_id& key) {
		return key.first >= m_clip.tracks.size() || key.second >= m_clip.tracks[key.first].times.size();
	});
	if (m_track && *m_track >= m_clip.tracks.size()) m_track.reset();
	if (m_event && *m_event >= m_clip.events.size()) m_event.reset();
	m_cursor = std::clamp(m_cursor, 0.0f, length());
}

void edt::timeline_window_model::toggle_expanded(const std::string& group)
{
	if (!m_expanded.erase(group)) m_expanded.insert(group);
}

void edt::timeline_window_model::expand_group_of(std::size_t track)
{
	if (track < m_clip.tracks.size()) m_expanded.insert(group_label(m_clip.tracks[track].target));
}

void edt::timeline_window_model::select(key_id key)
{
	m_selection = { key };
	m_track = key.first;
	m_event.reset();
}

void edt::timeline_window_model::toggle(key_id key)
{
	if (!m_selection.erase(key)) m_selection.insert(key);
	m_track = key.first;
	m_event.reset();
}

void edt::timeline_window_model::select_range(key_id key)
{
	auto last = m_selection.upper_bound({ key.first, static_cast<std::size_t>(-1) });
	if (last == m_selection.begin() || std::prev(last)->first != key.first) {
		select(key);
		return;
	}
	const std::size_t from = std::prev(last)->second;
	for (std::size_t i = std::min(from, key.second); i <= std::max(from, key.second); ++i) m_selection.insert({ key.first, i });
	m_track = key.first;
}

void edt::timeline_window_model::set_hidden(std::vector<bool> hidden)
{
	m_hidden = std::move(hidden);
	std::erase_if(m_selection, [this](const key_id& key) { return is_hidden(key.first); });
	if (m_track && is_hidden(*m_track)) m_track.reset();
}

void edt::timeline_window_model::select_all()
{
	const auto whole = [this](std::size_t track) {
		if (is_hidden(track)) return;
		for (std::size_t i = 0; i < m_clip.tracks[track].times.size(); ++i) m_selection.insert({ track, i });
	};
	if (m_track) {
		const std::size_t before = m_selection.size();
		whole(*m_track);
		if (m_selection.size() != before) return;
	}
	for (std::size_t i = 0; i < m_clip.tracks.size(); ++i) whole(i);
}

void edt::timeline_window_model::set_cursor(float time)
{
	m_cursor = std::clamp(time, 0.0f, length());
}

float edt::timeline_window_model::snapped(float time) const
{
	return m_snap > 0.0f ? std::round(time / m_snap) * m_snap : time;
}

void edt::timeline_window_model::step_cursor(int steps)
{
	const float step = m_snap > 0.0f ? m_snap : 1.0f / 30.0f;
	set_cursor((std::round(m_cursor / step) + static_cast<float>(steps)) * step);
}

void edt::timeline_window_model::jump_to_key(int direction)
{
	if (!m_track || *m_track >= m_clip.tracks.size()) return;
	const std::vector<float>& times = m_clip.tracks[*m_track].times;
	if (direction > 0) {
		const auto next = std::ranges::upper_bound(times, m_cursor + timeline_edit::k_min_key_gap);
		if (next != times.end()) set_cursor(*next);
	} else {
		const auto here = std::ranges::lower_bound(times, m_cursor - timeline_edit::k_min_key_gap);
		if (here != times.begin()) set_cursor(*std::prev(here));
	}
}

void edt::timeline_window_model::zoom(float factor, float x)
{
	const float anchor = time_at(x);
	m_pixels_per_second = std::clamp(m_pixels_per_second * factor, k_min_pixels_per_second, k_max_pixels_per_second);
	m_scroll = std::max(0.0f, anchor - x / m_pixels_per_second);
}

void edt::timeline_window_model::pan(float pixels)
{
	m_scroll = std::clamp(m_scroll + pixels / m_pixels_per_second, 0.0f, length());
}

void edt::timeline_window_model::fit(float width)
{
	if (width <= 0.0f || !(m_clip.duration > 0.0f)) return;
	m_pixels_per_second = std::clamp(width / m_clip.duration, k_min_pixels_per_second, k_max_pixels_per_second);
	m_scroll = 0.0f;
}

json::value edt::timeline_window_model::value_at(std::size_t track, float time) const
{
	const scn::timeline_track& held = m_clip.tracks[track];
	std::size_t hint = 0;
	if (held.type == scn::timeline_value_type::enum_) return json::value(held.enums[scn::step_index(held, time, hint)]);
	if (held.type == scn::timeline_value_type::tag) return json::value(held.tags[scn::step_index(held, time, hint)].view());
	std::array<float, 4> out{};
	const std::size_t stride = scn::stride_of(held.type);
	if (held.type == scn::timeline_value_type::bool_) {
		out[0] = held.values[scn::step_index(held, time, hint)];
	} else {
		scn::sample(held, time, { out.data(), stride }, hint);
	}
	if (stride == 1) return json::value(out[0]);
	json::array list;
	for (std::size_t i = 0; i < stride; ++i) list.emplace_back(out[i]);
	return list;
}

edt::timeline_edit::result edt::timeline_window_model::add_key(json::object& timeline, std::size_t track, float time) const
{
	if (!usable(track)) {
		return { std::format("track {} cannot take a key: fix its problem first", track), std::format("/tracks/{}", track) };
	}
	return timeline_edit::set_key(timeline, track, time, value_at(track, time));
}

edt::timeline_edit::result edt::timeline_window_model::remove_selected(json::object& timeline) const
{
	std::vector<timeline_edit::key_ref> keys;
	keys.reserve(m_selection.size());
	for (auto it = m_selection.begin(); it != m_selection.end();) {
		const std::size_t track = it->first;
		std::size_t count = 0;
		for (; it != m_selection.end() && it->first == track; ++it, ++count) keys.push_back({ it->first, it->second });
		if (count >= m_clip.tracks[track].times.size()) {
			return { std::format("nothing was deleted: the selection holds every key of track {}, and a track keeps at least one", track),
				std::format("/tracks/{}", track) };
		}
	}
	return timeline_edit::remove_keys(timeline, keys);
}

edt::timeline_edit::result edt::timeline_window_model::move_selected(json::object& timeline, float shift) const
{
	std::vector<timeline_edit::key_ref> keys;
	keys.reserve(m_selection.size());
	for (const key_id& key : m_selection) keys.push_back({ key.first, key.second });
	return timeline_edit::move_keys(timeline, keys, shift);
}

json::value edt::timeline_window_model::interp_at(key_id key) const
{
	const scn::timeline_track& held = m_clip.tracks[key.first];
	if (key.second + 1 >= held.times.size()) return nullptr;
	scn::timeline_interp_list one;
	one.segments = { scn::interp_of(held, key.second) };
	const json::value written = desc::json_codec<scn::timeline_interp_list>::to_json(one);
	const json::array* entries = written.if_array();
	return entries && !entries->empty() ? entries->front() : written;
}

edt::timeline_edit::result edt::timeline_window_model::move_event(json::object& timeline, std::size_t event, float time) const
{
	const json::value* list = timeline.if_contains("events");
	const json::array* events = list ? list->if_array() : nullptr;
	const json::object* held = events && event < events->size() ? (*events)[event].if_object() : nullptr;
	if (!held) return { "no such event", "/events" };
	const json::value* name = held->if_contains("name");
	const json::value* data = held->if_contains("data");
	const std::string kept_name = name && name->is_string() ? std::string{ name->get_string() } : std::string{};
	const json::value kept_data = data ? *data : json::value();
	return timeline_edit::set_event(timeline, event, std::clamp(time, 0.0f, length()), kept_name, kept_data);
}

edt::timeline_clipboard edt::timeline_window_model::copy_selected() const
{
	timeline_clipboard out;
	float first = std::numeric_limits<float>::max();
	for (const key_id& key : m_selection) {
		if (usable(key.first)) first = std::min(first, m_clip.tracks[key.first].times[key.second]);
	}
	for (const key_id& key : m_selection) {
		if (!usable(key.first)) continue;
		const scn::timeline_track& held = m_clip.tracks[key.first];
		timeline_clipboard::key copied{ held.target, held.component, held.path, held.type, held.times[key.second] - first, {}, interp_at(key) };
		if (held.type == scn::timeline_value_type::enum_) {
			copied.value = json::value(held.enums[key.second]);
		} else if (held.type == scn::timeline_value_type::tag) {
			copied.value = json::value(held.tags[key.second].view());
		} else {
			const std::size_t stride = scn::stride_of(held.type);
			json::array numbers;
			for (std::size_t i = 0; i < stride; ++i) numbers.push_back(desc::float_json_number(held.values[key.second * stride + i]));
			copied.value = stride == 1 ? numbers.front() : json::value(std::move(numbers));
		}
		out.keys.push_back(std::move(copied));
	}
	return out;
}

edt::timeline_window_model::paste_plan edt::timeline_window_model::plan_paste(const timeline_clipboard& clipboard, float time) const
{
	paste_plan out;
	if (clipboard.keys.empty()) {
		out.refused = "nothing is copied";
		return out;
	}
	const auto same_address = [](const auto& a, const auto& b) {
		return a.target == b.target && a.component == b.component && a.path == b.path;
	};
	const timeline_clipboard::key& leading = clipboard.keys.front();
	const bool one_track = std::ranges::all_of(clipboard.keys, [&](const timeline_clipboard::key& key) { return same_address(key, leading); });
	// A name of an enum or a tag means something for its own field only.
	const bool of_its_field = leading.type == scn::timeline_value_type::enum_ || leading.type == scn::timeline_value_type::tag;
	const bool into_selected = one_track && !of_its_field && m_track && *m_track < m_clip.tracks.size()
		&& m_clip.tracks[*m_track].type == leading.type;
	float last = 0.0f;
	for (const timeline_clipboard::key& key : clipboard.keys) {
		std::size_t track = into_selected ? *m_track : 0;
		if (!into_selected) {
			while (track < m_clip.tracks.size() && !(same_address(m_clip.tracks[track], key) && m_clip.tracks[track].type == key.type)) ++track;
		}
		if (track == m_clip.tracks.size()) {
			const std::string under = key.target.empty() ? std::string{} : group_label(key.target) + ": ";
			out.refused = std::format("the clip has no track {}{}{}", under, key.component, key.path);
			out.missing = { key.target, key.component + key.path };
			return out;
		}
		if (!usable(track)) {
			out.refused = std::format("track {} cannot take a key: fix its problem first", track);
			return out;
		}
		out.keys.push_back({ track, time + key.offset, key.value, key.interp });
		last = std::max(last, time + key.offset);
	}
	if (last > m_clip.duration) {
		out.needs_duration = last;
		out.refused = std::format("the keys go past the end of the clip, to {:.3f} s", last);
	}
	return out;
}

void edt::timeline_window_model::select_pasted(std::span<const timeline_edit::pasted_key> keys)
{
	clear_selection();
	for (const timeline_edit::pasted_key& key : keys) {
		if (key.track >= m_clip.tracks.size()) continue;
		const std::vector<float>& times = m_clip.tracks[key.track].times;
		for (std::size_t i = 0; i < times.size(); ++i) {
			if (std::abs(times[i] - key.time) < timeline_edit::k_min_key_gap) select_also({ key.track, i });
		}
	}
}
