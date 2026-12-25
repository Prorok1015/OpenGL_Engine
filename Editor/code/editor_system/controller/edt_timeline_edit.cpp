#include "edt_timeline_edit.h"
#include <snk/desc/desc_describe.h>
#include <snk/desc/desc_float_text.h>
#include <snk/desc/desc_schema_ops.h>
#include <boost/json.hpp>
#include <algorithm>
#include <cmath>
#include <format>
#include <optional>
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

	// The problem of the edited track or event, or one that refuses the file: the rest of the file may already have its own.
	result checked(json::object& timeline, json::object edited, std::size_t track, std::size_t event, std::size_t index)
	{
		constexpr std::size_t none = static_cast<std::size_t>(-1);
		for (const scn::timeline_problem& problem : scn::timeline_problems(read(edited))) {
			if (problem.refuses_file || (track != none && problem.track == track) || (event != none && problem.event == event)) {
				return failure(problem.reason, problem.pointer);
			}
		}
		timeline = std::move(edited);
		return done(index);
	}

	constexpr std::size_t k_none = static_cast<std::size_t>(-1);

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

	float duration_of(const json::object& timeline)
	{
		return read(json::object{ { "duration", timeline.contains("duration") ? timeline.at("duration") : json::value(1.0) } }).duration;
	}

	// The key within k_min_key_gap of `time`; k_none: none.
	std::size_t key_at(const std::vector<float>& times, float time)
	{
		for (std::size_t i = 0; i < times.size(); ++i) {
			if (std::abs(times[i] - time) < k_min_key_gap) return i;
		}
		return k_none;
	}

	// The list of a track's keys of one kind, stride entries per key.
	bool holds_keys(const json::object& track, std::string_view name, std::size_t entries)
	{
		const json::value* list = track.if_contains(name);
		return list && list->is_array() && list->get_array().size() == entries;
	}

	json::object marker_of(float time, std::string_view name, const json::value& data)
	{
		json::object out{ { "time", desc::float_json_number(time) }, { "name", name } };
		if (!data.is_null()) out["data"] = data;
		return out;
	}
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

	json::object edited = timeline;
	json::array& tracks = ensure_list(edited, "tracks");
	const std::size_t index = tracks.size();
	tracks.push_back(std::move(track));
	return checked(timeline, std::move(edited), index, k_none, index);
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
	json::object edited = timeline;
	json::object* held = item_of(edited, "tracks", track);
	if (!held) return failure("no such track", "/tracks");
	const std::string at = std::format("/tracks/{}", track);
	const std::optional<scn::timeline_value_type> type = type_of(*held);
	if (!type) return failure("the type of the track is unknown", at + "/type");
	const std::optional<json::array> entries = entries_of(*type, value);
	if (!entries) return failure("the value does not fit the type of the track", at);

	const std::vector<float> times = times_of(*held);
	const std::string_view list = keys_name(*type);
	const std::size_t per_key = entries->size();
	if (!holds_keys(*held, list, times.size() * per_key)) return failure("the keys of the track do not match its times", at);
	json::array& keys = (*held)[list].get_array();

	std::size_t index = key_at(times, time);
	if (index != k_none) {
		for (std::size_t i = 0; i < per_key; ++i) keys[index * per_key + i] = (*entries)[i];
		return checked(timeline, std::move(edited), track, k_none, index);
	}
	index = static_cast<std::size_t>(std::ranges::lower_bound(times, time) - times.begin());
	json::array& stored_times = (*held)["times"].get_array();
	stored_times.insert(stored_times.begin() + static_cast<std::ptrdiff_t>(index), desc::float_json_number(time));
	keys.insert(keys.begin() + static_cast<std::ptrdiff_t>(index * per_key), entries->begin(), entries->end());
	if (json::value* interp = held->if_contains("interp"); interp && interp->is_array()) {
		json::array& segments = interp->get_array();
		const std::size_t from = index == 0 ? 0 : index - 1;
		const json::value split = from < segments.size() ? segments[from] : json::value(default_interp(*type));
		segments.insert(segments.begin() + static_cast<std::ptrdiff_t>(std::min(index, segments.size())), split);
	}
	return checked(timeline, std::move(edited), track, k_none, index);
}

edt::timeline_edit::result edt::timeline_edit::move_key(json::object& timeline, std::size_t track, std::size_t key, float time)
{
	if (auto refused = refused_whole(timeline)) return *refused;
	if (!std::isfinite(time)) return failure("a key time is a finite number");
	json::object edited = timeline;
	json::object* held = item_of(edited, "tracks", track);
	if (!held) return failure("no such track", "/tracks");
	const std::vector<float> times = times_of(*held);
	if (key >= times.size()) return failure("no such key", std::format("/tracks/{}/times", track));
	const float lowest = key == 0 ? 0.0f : times[key - 1] + k_min_key_gap;
	const float highest = key + 1 == times.size() ? duration_of(edited) : times[key + 1] - k_min_key_gap;
	// Neighbours closer than twice the gap leave no room: the key stays.
	const float moved = lowest <= highest ? std::clamp(time, lowest, highest) : times[key];
	(*held)["times"].get_array()[key] = desc::float_json_number(moved);
	return checked(timeline, std::move(edited), track, k_none, key);
}

edt::timeline_edit::result edt::timeline_edit::remove_key(json::object& timeline, std::size_t track, std::size_t key)
{
	if (auto refused = refused_whole(timeline)) return *refused;
	json::object edited = timeline;
	json::object* held = item_of(edited, "tracks", track);
	if (!held) return failure("no such track", "/tracks");
	const std::string at = std::format("/tracks/{}", track);
	const std::vector<float> times = times_of(*held);
	if (key >= times.size()) return failure("no such key", at + "/times");
	if (times.size() == 1) return failure("the last key of a track: remove the track instead", at + "/times");
	const std::optional<scn::timeline_value_type> type = type_of(*held);
	if (!type) return failure("the type of the track is unknown", at + "/type");
	const std::size_t per_key = scn::stride_of(*type) == 0 ? 1 : scn::stride_of(*type);
	const std::string_view list = keys_name(*type);
	if (!holds_keys(*held, list, times.size() * per_key)) return failure("the keys of the track do not match its times", at);

	json::array& stored_times = (*held)["times"].get_array();
	stored_times.erase(stored_times.begin() + static_cast<std::ptrdiff_t>(key));
	json::array& keys = (*held)[list].get_array();
	const auto first = keys.begin() + static_cast<std::ptrdiff_t>(key * per_key);
	keys.erase(first, first + static_cast<std::ptrdiff_t>(per_key));
	// The two segments at the key become one, with the interpolation of the left one.
	if (json::value* interp = held->if_contains("interp"); interp && interp->is_array() && !interp->get_array().empty()) {
		json::array& segments = interp->get_array();
		segments.erase(segments.begin() + static_cast<std::ptrdiff_t>(std::min(key, segments.size() - 1)));
	}
	timeline = std::move(edited);
	return done(key);
}

edt::timeline_edit::result edt::timeline_edit::set_interp(json::object& timeline, std::size_t track, std::size_t segment,
	const json::value& interp)
{
	if (auto refused = refused_whole(timeline)) return *refused;
	json::object edited = timeline;
	json::object* held = item_of(edited, "tracks", track);
	if (!held) return failure("no such track", "/tracks");
	const std::string at = std::format("/tracks/{}/interp", track);
	const std::optional<scn::timeline_value_type> type = type_of(*held);
	if (!type) return failure("the type of the track is unknown", at);
	const std::vector<float> times = times_of(*held);
	if (segment + 1 >= times.size()) return failure("no such segment", at);
	scn::timeline_interp_list parsed;
	if (interp.is_array() || interp.is_null() || !desc::json_codec<scn::timeline_interp_list>::from_json(parsed, interp)) {
		return failure("an interpolation is a name or {\"bezier\": [x1, y1, x2, y2]}", at);
	}

	const json::value* written = held->if_contains("interp");
	const json::value every = written && !written->is_array() ? *written : json::value(default_interp(*type));
	if (!written || !written->is_array()) (*held)["interp"] = json::array(times.size() - 1, every);
	json::array& segments = (*held)["interp"].get_array();
	if (segment >= segments.size()) return failure("the interpolation of the track does not match its keys", at);
	segments[segment] = interp;
	return checked(timeline, std::move(edited), track, k_none, segment);
}

edt::timeline_edit::result edt::timeline_edit::add_event(json::object& timeline, float time, std::string_view name, const json::value& data)
{
	if (auto refused = refused_whole(timeline)) return *refused;
	if (!std::isfinite(time)) return failure("the time of an event is a finite number");
	json::object edited = timeline;
	json::array& events = ensure_list(edited, "events");
	const std::size_t index = events.size();
	events.push_back(marker_of(time, name, data));
	return checked(timeline, std::move(edited), k_none, index, index);
}

edt::timeline_edit::result edt::timeline_edit::set_event(json::object& timeline, std::size_t event, float time, std::string_view name,
	const json::value& data)
{
	if (auto refused = refused_whole(timeline)) return *refused;
	json::object edited = timeline;
	if (!std::isfinite(time)) return failure("the time of an event is a finite number");
	json::object* held = item_of(edited, "events", event);
	if (!held) return failure("no such event", "/events");
	*held = marker_of(time, name, data);
	return checked(timeline, std::move(edited), k_none, event, event);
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
	if (!std::isfinite(duration)) return failure("the duration is a finite number", "/duration");
	json::object edited = timeline;
	edited["duration"] = desc::float_json_number(duration);
	const std::vector<scn::timeline_problem> before = scn::timeline_problems(read(timeline));
	for (const scn::timeline_problem& problem : scn::timeline_problems(read(edited))) {
		const bool known = std::ranges::any_of(before, [&](const scn::timeline_problem& old) {
			return old.pointer == problem.pointer && !problem.refuses_file;
		});
		if (!known) return failure(problem.reason, problem.pointer);
	}
	timeline = std::move(edited);
	return done();
}

edt::timeline_edit::result edt::timeline_edit::set_wrap(json::object& timeline, scn::timeline_wrap wrap)
{
	if (auto refused = refused_whole(timeline)) return *refused;
	timeline["wrap"] = desc::enum_item_name(wrap);
	return done();
}
