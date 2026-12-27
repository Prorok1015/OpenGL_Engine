#include "edt_timeline_edit.h"
#include <snk/desc/desc_describe.h>
#include <snk/desc/desc_float_text.h>
#include <snk/desc/desc_schema_ops.h>
#include <boost/json.hpp>
#include <snk/scene/scn_timeline_limits.h>
#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <optional>
#include <tuple>
#include <utility>

namespace
{
	namespace json = boost::json;
	using edt::timeline_edit::k_min_key_gap;
	using edt::timeline_edit::result;

	result failure(std::string error, std::string pointer = {}) { return { std::move(error), std::move(pointer), 0 }; }
	result done(std::size_t index = 0) { return { {}, {}, index }; }

	std::optional<result> refused_whole(const json::object& timeline)
	{
		if (!timeline.contains("__parent")) return std::nullopt;
		return failure("a timeline with a __parent is not edited here: an edited list would copy the whole list of the parent", "/__parent");
	}

	scn::timeline_desc read(const json::object& timeline)
	{
		scn::timeline_desc out;
		desc::deserialize(scn::timeline_desc::binding(), &out, timeline);
		return out;
	}

	json::array* list_of(json::object& timeline, std::string_view name)
	{
		json::value* value = timeline.if_contains(name);
		return value ? value->if_array() : nullptr;
	}

	json::object* item_of(json::object& timeline, std::string_view list, std::size_t index)
	{
		json::array* items = list_of(timeline, list);
		return items && index < items->size() ? (*items)[index].if_object() : nullptr;
	}

	json::array& ensure_list(json::object& timeline, std::string_view name)
	{
		json::value& value = timeline[name];
		if (!value.is_array()) value.emplace_array();
		return value.get_array();
	}

	constexpr std::size_t k_none = static_cast<std::size_t>(-1);

	float duration_of(const json::object& timeline)
	{
		const json::value* duration = timeline.if_contains("duration");
		return duration && duration->is_number() ? static_cast<float>(duration->to_number<double>()) : scn::timeline_desc{}.duration;
	}

	// The first problem of one track or event, judged in a timeline that holds nothing else: an edit costs what it
	// edits, not the whole clip. `item` is handed back as it was. Of the rules of timeline_problems only these look
	// further than one item: the duration (given here), the limits on the number of tracks and events (add_*), and a
	// repeated address (add_track).
	std::optional<result> problem_of(const json::object& timeline, std::string_view list, json::object& item, std::size_t index)
	{
		json::object probe{ { "duration", desc::float_json_number(duration_of(timeline)) }, { list, json::array{} } };
		json::array& items = probe[list].get_array();
		items.push_back(std::move(item));
		const std::vector<scn::timeline_problem> problems = scn::timeline_problems(read(probe));
		item = std::move(probe[list].get_array().front().get_object());
		if (problems.empty()) return std::nullopt;
		std::string pointer = problems.front().pointer;
		const std::string first = std::format("/{}/0", list);
		if (pointer.starts_with(first)) pointer = std::format("/{}/{}", list, index) + pointer.substr(first.size());
		return failure(problems.front().reason, std::move(pointer));
	}

	// Puts the edited copy of the item at `index` of `list`, when it has no problem.
	result replace_item(json::object& timeline, std::string_view list, std::size_t index, json::object item, std::size_t made)
	{
		if (auto problem = problem_of(timeline, list, item, index)) return *problem;
		(*list_of(timeline, list))[index] = std::move(item);
		return done(made);
	}

	result append_item(json::object& timeline, std::string_view list, json::object item)
	{
		const json::array* held = list_of(timeline, list);
		const std::size_t index = held ? held->size() : 0;
		if (index >= (list == "tracks" ? scn::k_timeline_max_tracks : scn::k_timeline_max_events)) {
			return failure(std::format("the timeline has as many {} as a file holds", list), std::format("/{}", list));
		}
		if (auto problem = problem_of(timeline, list, item, index)) return *problem;
		ensure_list(timeline, list).push_back(std::move(item));
		return done(index);
	}

	std::optional<scn::timeline_value_type> type_of(const json::object& track)
	{
		const json::value* type = track.if_contains("type");
		if (!type) return scn::timeline_value_type::float_;
		// The reader keeps the default for a name it does not know.
		const scn::timeline_desc probe = read(json::object{ { "tracks", json::array{ json::object{ { "type", *type } } } } });
		if (probe.tracks.empty() || !type->is_string() || desc::enum_item_name(probe.tracks.front().type) != type->get_string()) return std::nullopt;
		return probe.tracks.front().type;
	}

	std::string_view keys_name(scn::timeline_value_type type)
	{
		if (type == scn::timeline_value_type::tag) return "tags";
		return type == scn::timeline_value_type::enum_ ? "enums" : "values";
	}

	// The entries one key takes in its list; nullopt: `value` is no value of the type.
	std::optional<json::array> entries_of(scn::timeline_value_type type, const json::value& value)
	{
		if (type == scn::timeline_value_type::tag || type == scn::timeline_value_type::enum_) {
			if (!value.is_string() || value.get_string().empty()) return std::nullopt;
			return json::array{ value };
		}
		if (type == scn::timeline_value_type::bool_ && value.is_bool()) return json::array{ desc::float_json_number(value.get_bool() ? 1.0f : 0.0f) };
		const auto number = [](const json::value& in) -> std::optional<float> {
			if (!in.is_number()) return std::nullopt;
			const float out = static_cast<float>(in.to_number<double>());
			return std::isfinite(out) ? std::optional{ out } : std::nullopt;
		};
		const std::size_t stride = scn::stride_of(type);
		json::array out;
		if (stride == 1) {
			const std::optional<float> held = number(value);
			if (!held) return std::nullopt;
			out.push_back(desc::float_json_number(*held));
			return out;
		}
		const json::array* items = value.if_array();
		if (!items || items->size() != stride) return std::nullopt;
		for (const json::value& item : *items) {
			const std::optional<float> held = number(item);
			if (!held) return std::nullopt;
			out.push_back(desc::float_json_number(*held));
		}
		return out;
	}

	std::vector<float> times_of(const json::object& track)
	{
		std::vector<float> out;
		const json::value* times = track.if_contains("times");
		const json::array* items = times ? times->if_array() : nullptr;
		if (!items) return out;
		out.reserve(items->size());
		for (const json::value& item : *items) out.push_back(item.is_number() ? static_cast<float>(item.to_number<double>()) : 0.0f);
		return out;
	}

	json::string_view default_interp(scn::timeline_value_type type)
	{
		if (scn::is_stepped(type)) return "step";
		return type == scn::timeline_value_type::quat ? "slerp" : "linear";
	}

	// The nearest key within k_min_key_gap of `time`; k_none: none.
	std::size_t key_at(const std::vector<float>& times, float time)
	{
		std::size_t found = k_none;
		for (std::size_t i = 0; i < times.size(); ++i) {
			if (std::abs(times[i] - time) < k_min_key_gap && (found == k_none || std::abs(times[i] - time) < std::abs(times[found] - time))) found = i;
		}
		return found;
	}

	// Puts one key into the copy of a track: `times` are the track's and follow it. The index of the key.
	std::size_t put_key(json::object& held, scn::timeline_value_type type, std::vector<float>& times, float time, const json::array& entries)
	{
		const std::size_t per_key = entries.size();
		json::array& keys = held[keys_name(type)].get_array();
		std::size_t index = key_at(times, time);
		if (index != k_none) {
			for (std::size_t i = 0; i < per_key; ++i) keys[index * per_key + i] = entries[i];
			return index;
		}
		index = static_cast<std::size_t>(std::ranges::lower_bound(times, time) - times.begin());
		json::array& stored_times = held["times"].get_array();
		stored_times.insert(stored_times.begin() + static_cast<std::ptrdiff_t>(index), desc::float_json_number(time));
		times.insert(times.begin() + static_cast<std::ptrdiff_t>(index), time);
		keys.insert(keys.begin() + static_cast<std::ptrdiff_t>(index * per_key), entries.begin(), entries.end());
		if (json::value* interp = held.if_contains("interp"); interp && interp->is_array()) {
			json::array& segments = interp->get_array();
			const std::size_t from = index == 0 ? 0 : index - 1;
			const json::value split = from < segments.size() ? segments[from] : json::value(default_interp(type));
			segments.insert(segments.begin() + static_cast<std::ptrdiff_t>(std::min(index, segments.size())), split);
		}
		return index;
	}

	bool is_interp_entry(const json::value& interp)
	{
		scn::timeline_interp_list parsed;
		// Read as one entry of a list: a bezier object is no whole "interp", only a segment of one.
		return desc::json_codec<scn::timeline_interp_list>::from_json(parsed, json::array{ interp });
	}

	// "interp" of the copy of a track as one entry per segment.
	json::array& interp_list(json::object& held, scn::timeline_value_type type, std::size_t keys)
	{
		const json::value* written = held.if_contains("interp");
		if (!written || !written->is_array()) {
			const json::value every = written ? *written : json::value(default_interp(type));
			held["interp"] = json::array(keys > 0 ? keys - 1 : 0, every);
		}
		return held["interp"].get_array();
	}

	// The list of a track's keys of one kind, stride entries per key.
	bool holds_keys(const json::object& track, std::string_view name, std::size_t entries)
	{
		const json::value* list = track.if_contains(name);
		return list && list->is_array() && list->get_array().size() == entries;
	}
}

std::vector<std::string> edt::timeline_edit::problems_of(const json::object& timeline)
{
	std::vector<std::string> out;
	for (const scn::timeline_problem& problem : scn::timeline_problems(read(timeline))) out.push_back(problem.reason);
	return out;
}

edt::timeline_edit::result edt::timeline_edit::add_track(json::object& timeline, const track_address& address,
	scn::timeline_value_type type, float time, const json::value& value)
{
	if (auto refused = refused_whole(timeline)) return *refused;
	const std::optional<json::array> entries = entries_of(type, value);
	if (!entries) return failure("the value does not fit the type of the track");
	if (!std::isfinite(time)) return failure("a key time is a finite number");
	json::array target;
	for (const std::string& id : address.target) target.emplace_back(id);
	json::object track{ { "target", std::move(target) }, { "component", address.component }, { "path", address.path },
		{ "type", desc::enum_item_name(type) }, { "times", json::array{ desc::float_json_number(time) } } };
	track[keys_name(type)] = *entries;

	if (const json::array* tracks = list_of(timeline, "tracks")) {
		for (std::size_t i = 0; i < tracks->size(); ++i) {
			const json::object* other = (*tracks)[i].if_object();
			const auto same = [&](std::string_view key) {
				const json::value* held = other->if_contains(key);
				return held && *held == track.at(key);
			};
			const json::value* other_target = other ? other->if_contains("target") : nullptr;
			const bool same_target = other_target ? *other_target == track.at("target") : address.target.empty();
			if (other && same_target && same("component") && same("path")) {
				return failure(std::format("the same target, component and path as /tracks/{}", i), "/tracks");
			}
		}
	}
	return append_item(timeline, "tracks", std::move(track));
}

edt::timeline_edit::result edt::timeline_edit::remove_track(json::object& timeline, std::size_t track)
{
	if (auto refused = refused_whole(timeline)) return *refused;
	json::array* tracks = list_of(timeline, "tracks");
	if (!tracks || track >= tracks->size()) return failure("no such track", "/tracks");
	tracks->erase(tracks->begin() + static_cast<std::ptrdiff_t>(track));
	return done(track);
}

edt::timeline_edit::result edt::timeline_edit::set_key(json::object& timeline, std::size_t track, float time, const json::value& value)
{
	if (auto refused = refused_whole(timeline)) return *refused;
	if (!std::isfinite(time)) return failure("a key time is a finite number");
	const json::object* original = item_of(timeline, "tracks", track);
	if (!original) return failure("no such track", "/tracks");
	json::object edited = *original;
	json::object* held = &edited;
	const std::string at = std::format("/tracks/{}", track);
	const std::optional<scn::timeline_value_type> type = type_of(*held);
	if (!type) return failure("the type of the track is unknown", at + "/type");
	const std::optional<json::array> entries = entries_of(*type, value);
	if (!entries) return failure("the value does not fit the type of the track", at);

	std::vector<float> times = times_of(*held);
	if (!holds_keys(*held, keys_name(*type), times.size() * entries->size())) return failure("the keys of the track do not match its times", at);
	const std::size_t index = put_key(*held, *type, times, time, *entries);
	return replace_item(timeline, "tracks", track, std::move(edited), index);
}

edt::timeline_edit::result edt::timeline_edit::move_key(json::object& timeline, std::size_t track, std::size_t key, float time)
{
	const json::object* held = item_of(timeline, "tracks", track);
	if (!held) return failure("no such track", "/tracks");
	const std::vector<float> times = times_of(*held);
	if (key >= times.size()) return failure("no such key", std::format("/tracks/{}/times", track));
	const key_ref one{ track, key };
	result out = move_keys(timeline, { &one, 1 }, time - times[key]);
	if (out) out.index = key;
	return out;
}

edt::timeline_edit::result edt::timeline_edit::move_keys(json::object& timeline, std::span<const key_ref> keys, float shift)
{
	if (auto refused = refused_whole(timeline)) return *refused;
	if (!std::isfinite(shift)) return failure("a key time is a finite number");
	std::vector<key_ref> selected(keys.begin(), keys.end());
	const auto order = [](const key_ref& a, const key_ref& b) { return std::tie(a.track, a.key) < std::tie(b.track, b.key); };
	std::ranges::sort(selected, order);
	selected.erase(std::unique(selected.begin(), selected.end(),
		[](const key_ref& a, const key_ref& b) { return a.track == b.track && a.key == b.key; }), selected.end());

	struct moved_track
	{
		std::size_t track;
		std::vector<float> times;
		std::span<const key_ref> keys;
	};
	std::vector<moved_track> tracks;
	const float duration = duration_of(timeline);
	// The shifts no selected key is stopped by; 0 stays among them even between keys already closer than the gap.
	float lowest = -std::numeric_limits<float>::infinity();
	float highest = std::numeric_limits<float>::infinity();
	for (std::size_t first = 0; first < selected.size();) {
		const std::size_t track = selected[first].track;
		std::size_t end = first;
		while (end < selected.size() && selected[end].track == track) ++end;
		const json::object* held = item_of(timeline, "tracks", track);
		if (!held) return failure("no such track", "/tracks");
		moved_track moved{ track, times_of(*held), std::span<const key_ref>(selected).subspan(first, end - first) };
		const std::vector<float>& times = moved.times;
		for (std::size_t i = 0; i < moved.keys.size(); ++i) {
			const std::size_t key = moved.keys[i].key;
			if (key >= times.size()) return failure("no such key", std::format("/tracks/{}/times", track));
			// Only the ends of a run of selected keys meet a key that stays.
			if (i == 0 || moved.keys[i - 1].key + 1 != key) {
				const float stop = key == 0 ? 0.0f : times[key - 1] + k_min_key_gap;
				lowest = std::max(lowest, std::min(stop - times[key], 0.0f));
			}
			if (i + 1 == moved.keys.size() || moved.keys[i + 1].key != key + 1) {
				const float stop = key + 1 == times.size() ? duration : times[key + 1] - k_min_key_gap;
				highest = std::min(highest, std::max(stop - times[key], 0.0f));
			}
		}
		tracks.push_back(std::move(moved));
		first = end;
	}
	if (tracks.empty()) return done();
	const float allowed = std::clamp(shift, lowest, highest);

	std::vector<std::pair<std::size_t, json::object>> edited;
	edited.reserve(tracks.size());
	for (const moved_track& moved : tracks) {
		json::object track = *item_of(timeline, "tracks", moved.track);
		json::array& stored = track["times"].get_array();
		for (const key_ref& ref : moved.keys) {
			const float time = std::clamp(moved.times[ref.key] + allowed, 0.0f, std::max(duration, 0.0f));
			stored[ref.key] = desc::float_json_number(time);
		}
		if (auto problem = problem_of(timeline, "tracks", track, moved.track)) return *problem;
		edited.emplace_back(moved.track, std::move(track));
	}
	for (auto& [index, track] : edited) (*list_of(timeline, "tracks"))[index] = std::move(track);
	result out = done();
	out.shift = allowed;
	return out;
}

edt::timeline_edit::result edt::timeline_edit::remove_keys(json::object& timeline, std::span<const key_ref> keys)
{
	if (auto refused = refused_whole(timeline)) return *refused;
	std::vector<key_ref> selected(keys.begin(), keys.end());
	// From the last key on, so the indices still to be removed stay what they were.
	std::ranges::sort(selected, [](const key_ref& a, const key_ref& b) { return std::tie(a.track, a.key) > std::tie(b.track, b.key); });
	selected.erase(std::unique(selected.begin(), selected.end(),
		[](const key_ref& a, const key_ref& b) { return a.track == b.track && a.key == b.key; }), selected.end());

	std::vector<std::pair<std::size_t, json::object>> edited;
	for (std::size_t first = 0; first < selected.size();) {
		const std::size_t track = selected[first].track;
		std::size_t end = first;
		while (end < selected.size() && selected[end].track == track) ++end;
		const json::object* original = item_of(timeline, "tracks", track);
		if (!original) return failure("no such track", "/tracks");
		json::object held = *original;
		const std::string at = std::format("/tracks/{}", track);
		const std::vector<float> times = times_of(held);
		if (selected[first].key >= times.size()) return failure("no such key", at + "/times");
		if (end - first >= times.size()) return failure("the last key of a track: remove the track instead", at + "/times");
		const std::optional<scn::timeline_value_type> type = type_of(held);
		if (!type) return failure("the type of the track is unknown", at + "/type");
		const std::size_t per_key = scn::stride_of(*type) == 0 ? 1 : scn::stride_of(*type);
		const std::string_view list = keys_name(*type);
		if (!holds_keys(held, list, times.size() * per_key)) return failure("the keys of the track do not match its times", at);

		json::array& stored_times = held["times"].get_array();
		json::array& stored = held[list].get_array();
		std::vector<bool> gone(times.size(), false);
		for (std::size_t i = first; i < end; ++i) gone[selected[i].key] = true;
		// The two segments at a key become one, with the interpolation of the left one; keys taken from the end take the
		// segments before them.
		std::size_t tail = times.size();
		while (tail > 0 && gone[tail - 1]) --tail;
		json::value* interp = held.if_contains("interp");
		const bool per_segment = interp && interp->is_array() && !interp->get_array().empty();
		std::vector<bool> segment_gone(per_segment ? interp->get_array().size() : 0, false);
		for (std::size_t key = 0; key < times.size(); ++key) {
			if (!gone[key] || !per_segment) continue;
			const std::size_t segment = key < tail ? key : key - 1;
			segment_gone[std::min(segment, segment_gone.size() - 1)] = true;
		}
		const auto kept = [](const json::array& from, const std::vector<bool>& drop, std::size_t each) {
			json::array out;
			out.reserve(from.size());
			for (std::size_t i = 0; i < from.size(); ++i) {
				if (i / each >= drop.size() || !drop[i / each]) out.push_back(from[i]);
			}
			return out;
		};
		stored_times = kept(stored_times, gone, 1);
		stored = kept(stored, gone, per_key);
		if (per_segment) interp->get_array() = kept(interp->get_array(), segment_gone, 1);
		edited.emplace_back(track, std::move(held));
		first = end;
	}
	for (auto& [index, track] : edited) (*list_of(timeline, "tracks"))[index] = std::move(track);
	return done(selected.empty() ? 0 : selected.back().key);
}

edt::timeline_edit::result edt::timeline_edit::remove_key(json::object& timeline, std::size_t track, std::size_t key)
{
	const key_ref one{ track, key };
	return remove_keys(timeline, { &one, 1 });
}

edt::timeline_edit::result edt::timeline_edit::set_interp(json::object& timeline, std::size_t track, std::size_t segment,
	const json::value& interp)
{
	const key_ref one{ track, segment };
	result out = set_interps(timeline, { &one, 1 }, interp);
	if (out) out.index = segment;
	return out;
}

edt::timeline_edit::result edt::timeline_edit::set_interps(json::object& timeline, std::span<const key_ref> segments,
	const json::value& interp)
{
	if (auto refused = refused_whole(timeline)) return *refused;
	std::vector<key_ref> sorted(segments.begin(), segments.end());
	std::ranges::stable_sort(sorted, {}, &key_ref::track);
	std::vector<std::pair<std::size_t, json::object>> edited;
	for (std::size_t first = 0; first < sorted.size();) {
		const std::size_t track = sorted[first].track;
		const json::object* original = item_of(timeline, "tracks", track);
		if (!original) return failure("no such track", "/tracks");
		json::object held = *original;
		const std::string at = std::format("/tracks/{}/interp", track);
		const std::optional<scn::timeline_value_type> type = type_of(held);
		if (!type) return failure("the type of the track is unknown", at);
		if (!is_interp_entry(interp)) return failure("an interpolation is a name or {\"bezier\": [x1, y1, x2, y2]}", at);
		const std::size_t keys = times_of(held).size();
		for (; first < sorted.size() && sorted[first].track == track; ++first) {
			if (sorted[first].key + 1 >= keys) return failure("no such segment", at);
			json::array& list = interp_list(held, *type, keys);
			if (sorted[first].key >= list.size()) return failure("the interpolation of the track does not match its keys", at);
			list[sorted[first].key] = interp;
		}
		if (auto problem = problem_of(timeline, "tracks", held, track)) return *problem;
		edited.emplace_back(track, std::move(held));
	}
	for (auto& [index, track] : edited) (*list_of(timeline, "tracks"))[index] = std::move(track);
	return done();
}

edt::timeline_edit::result edt::timeline_edit::paste_keys(json::object& timeline, std::span<const pasted_key> keys)
{
	if (auto refused = refused_whole(timeline)) return *refused;
	std::vector<const pasted_key*> sorted;
	sorted.reserve(keys.size());
	for (const pasted_key& key : keys) sorted.push_back(&key);
	std::ranges::stable_sort(sorted, {}, [](const pasted_key* key) { return key->track; });
	std::vector<std::pair<std::size_t, json::object>> edited;
	for (std::size_t first = 0; first < sorted.size();) {
		const std::size_t track = sorted[first]->track;
		std::size_t end = first;
		while (end < sorted.size() && sorted[end]->track == track) ++end;
		const json::object* original = item_of(timeline, "tracks", track);
		if (!original) return failure("no such track", "/tracks");
		json::object held = *original;
		const std::string at = std::format("/tracks/{}", track);
		const std::optional<scn::timeline_value_type> type = type_of(held);
		if (!type) return failure("the type of the track is unknown", at + "/type");
		std::vector<float> times = times_of(held);
		bool checked = false;
		for (std::size_t i = first; i < end; ++i) {
			const pasted_key& key = *sorted[i];
			if (!std::isfinite(key.time)) return failure("a key time is a finite number");
			const std::optional<json::array> entries = entries_of(*type, key.value);
			if (!entries) return failure("the value does not fit the type of the track", at);
			if (!checked && !holds_keys(held, keys_name(*type), times.size() * entries->size())) {
				return failure("the keys of the track do not match its times", at);
			}
			checked = true;
			put_key(held, *type, times, key.time, *entries);
		}
		// Only now: a key pasted later would split a segment pasted before it.
		for (std::size_t i = first; i < end; ++i) {
			const pasted_key& key = *sorted[i];
			if (key.interp.is_null()) continue;
			const std::size_t index = key_at(times, key.time);
			if (index == k_none || index + 1 >= times.size()) continue;
			if (!is_interp_entry(key.interp)) return failure("an interpolation is a name or {\"bezier\": [x1, y1, x2, y2]}", at + "/interp");
			json::array& list = interp_list(held, *type, times.size());
			if (index >= list.size()) return failure("the interpolation of the track does not match its keys", at + "/interp");
			list[index] = key.interp;
		}
		if (auto problem = problem_of(timeline, "tracks", held, track)) return *problem;
		edited.emplace_back(track, std::move(held));
		first = end;
	}
	for (auto& [index, track] : edited) (*list_of(timeline, "tracks"))[index] = std::move(track);
	return done();
}

edt::timeline_edit::result edt::timeline_edit::add_event(json::object& timeline, float time, std::string_view name, const json::value& data)
{
	if (auto refused = refused_whole(timeline)) return *refused;
	if (!std::isfinite(time)) return failure("the time of an event is a finite number");
	json::object marker{ { "time", desc::float_json_number(time) }, { "name", name } };
	if (!data.is_null()) marker["data"] = data;
	return append_item(timeline, "events", std::move(marker));
}

edt::timeline_edit::result edt::timeline_edit::set_event(json::object& timeline, std::size_t event, float time, std::string_view name,
	const json::value& data)
{
	if (auto refused = refused_whole(timeline)) return *refused;
	if (!std::isfinite(time)) return failure("the time of an event is a finite number");
	const json::object* original = item_of(timeline, "events", event);
	if (!original) return failure("no such event", "/events");
	// In place: a field this version does not know stays.
	json::object edited = *original;
	edited["time"] = desc::float_json_number(time);
	edited["name"] = name;
	if (data.is_null()) edited.erase("data");
	else edited["data"] = data;
	return replace_item(timeline, "events", event, std::move(edited), event);
}

edt::timeline_edit::result edt::timeline_edit::remove_event(json::object& timeline, std::size_t event)
{
	if (auto refused = refused_whole(timeline)) return *refused;
	json::array* events = list_of(timeline, "events");
	if (!events || event >= events->size()) return failure("no such event", "/events");
	events->erase(events->begin() + static_cast<std::ptrdiff_t>(event));
	return done(event);
}

edt::timeline_edit::result edt::timeline_edit::set_duration(json::object& timeline, float duration)
{
	if (auto refused = refused_whole(timeline)) return *refused;
	if (!std::isfinite(duration) || duration <= 0.0f) return failure("the duration is a finite number above 0", "/duration");
	if (const json::array* tracks = list_of(timeline, "tracks")) {
		for (std::size_t i = 0; i < tracks->size(); ++i) {
			const json::object* track = (*tracks)[i].if_object();
			const std::vector<float> times = track ? times_of(*track) : std::vector<float>{};
			for (std::size_t key = 0; key < times.size(); ++key) {
				if (times[key] > duration) return failure("a key would be left after the end", std::format("/tracks/{}/times/{}", i, key));
			}
		}
	}
	if (const json::array* events = list_of(timeline, "events")) {
		for (std::size_t i = 0; i < events->size(); ++i) {
			const json::object* event = (*events)[i].if_object();
			const json::value* time = event ? event->if_contains("time") : nullptr;
			if (time && time->is_number() && static_cast<float>(time->to_number<double>()) > duration) {
				return failure("an event would be left after the end", std::format("/events/{}/time", i));
			}
		}
	}
	timeline["duration"] = desc::float_json_number(duration);
	return done();
}

edt::timeline_edit::result edt::timeline_edit::set_wrap(json::object& timeline, scn::timeline_wrap wrap)
{
	if (auto refused = refused_whole(timeline)) return *refused;
	timeline["wrap"] = desc::enum_item_name(wrap);
	return done();
}
