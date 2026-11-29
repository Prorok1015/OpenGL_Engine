#include <snk/scene/scn_timeline_desc.h>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include <utility>
#include <snk/desc/desc_json_ops.h>
#include <snk/desc/desc_schema_ops.h>
#include <snk/desc/desc_system.h>
#include <snk/resource/res_diagnostics.h>

namespace {
	using interp_kind = scn::timeline_interp_kind;

	constexpr std::array<std::pair<interp_kind, std::string_view>, 6> k_interp_names{ {
		{ interp_kind::step, "step" },
		{ interp_kind::linear, "linear" },
		{ interp_kind::slerp, "slerp" },
		{ interp_kind::ease_in, "ease_in" },
		{ interp_kind::ease_out, "ease_out" },
		{ interp_kind::ease_in_out, "ease_in_out" },
	} };

	std::string_view name_of(interp_kind kind)
	{
		for (const auto& [known, name] : k_interp_names) {
			if (known == kind) return name;
		}
		return {};
	}

	std::string_view type_name(scn::timeline_value_type type)
	{
		return desc::enum_item_name(type);
	}

	// An integral value as an integer, any other as the double of the shortest text of the float: what the file had
	// reads back to the same text.
	json::value number_json(float value)
	{
		if (std::isfinite(value) && value == std::trunc(value) && std::fabs(value) < 1.0e15f) {
			return json::value(static_cast<std::int64_t>(value));
		}
		char buffer[32];
		const auto written = std::to_chars(buffer, buffer + sizeof(buffer), value);
		double shortest = static_cast<double>(value);
		if (written.ec == std::errc{}) {
			std::from_chars(buffer, written.ptr, shortest);
		}
		return json::value(shortest);
	}

	json::value entry_json(const scn::timeline_interp& interp)
	{
		if (interp.kind == interp_kind::unsupported) {
			return json::value(std::string_view{ interp.name });
		}
		if (interp.kind == interp_kind::bezier) {
			json::array points;
			points.reserve(4);
			for (const float point : interp.bezier) points.push_back(number_json(point));
			json::object entry;
			entry.emplace("bezier", std::move(points));
			return json::value(std::move(entry));
		}
		return json::value(name_of(interp.kind));
	}

	std::optional<scn::timeline_interp> entry_of(const json::value& in)
	{
		scn::timeline_interp out;
		if (const json::string* text = in.if_string()) {
			const std::string_view name{ text->data(), text->size() };
			for (const auto& [kind, known] : k_interp_names) {
				if (known == name) {
					out.kind = kind;
					return out;
				}
			}
			out.kind = interp_kind::unsupported;
			out.name = std::string{ name };
			return out;
		}
		const json::object* object = in.if_object();
		const json::value* points = object && object->size() == 1 ? object->if_contains("bezier") : nullptr;
		if (!points || !points->is_array() || points->as_array().size() != 4) {
			return std::nullopt;
		}
		out.kind = interp_kind::bezier;
		for (std::size_t i = 0; i < 4; ++i) {
			double number = 0.0;
			if (!desc::json_to_double(points->as_array()[i], number)) return std::nullopt;
			out.bezier[i] = static_cast<float>(number);
		}
		return out;
	}

	std::string at(std::string_view base, std::string_view key)
	{
		return std::format("{}/{}", base, key);
	}

	std::string at(std::string_view base, std::string_view key, std::size_t index)
	{
		return std::format("{}/{}/{}", base, key, index);
	}

	// A JSON pointer that starts with '/' and escapes '~' only as "~0" and "~1".
	bool is_field_pointer(std::string_view path)
	{
		if (!path.starts_with('/')) return false;
		for (std::size_t i = 0; i < path.size(); ++i) {
			if (path[i] == '~' && (i + 1 >= path.size() || (path[i + 1] != '0' && path[i + 1] != '1'))) return false;
		}
		return true;
	}

	std::string_view keys_name(scn::timeline_value_type type)
	{
		if (type == scn::timeline_value_type::tag) return "tags";
		if (type == scn::timeline_value_type::enum_) return "enums";
		return "values";
	}

	void check_interp(const scn::timeline_track& track, std::string_view base, std::size_t index, std::vector<scn::timeline_problem>& out)
	{
		const auto add = [&](std::string pointer, std::string reason) {
			out.push_back({ std::move(pointer), std::move(reason), index });
		};
		const std::vector<scn::timeline_interp>& segments = track.interp.segments;
		const std::size_t needed = track.times.empty() ? 0 : track.times.size() - 1;
		if (!track.interp.uniform && !segments.empty() && segments.size() != needed) {
			add(at(base, "interp"), std::format("{} entries for {} segments: one entry per segment, or one string for all of them",
				segments.size(), needed));
		}
		const std::string_view type = type_name(track.type);
		for (std::size_t i = 0; i < segments.size(); ++i) {
			const scn::timeline_interp& interp = segments[i];
			const std::string pointer = track.interp.uniform ? at(base, "interp") : at(base, "interp", i);
			if (interp.kind == interp_kind::unsupported) {
				add(pointer, interp.name == "hermite" ? std::string{ "hermite interpolation is not supported in v1" }
					: std::format("unknown interpolation '{}'", interp.name));
				continue;
			}
			if (scn::is_stepped(track.type) && interp.kind != interp_kind::step) {
				add(pointer, std::format("a {} track interpolates only by step", type));
				continue;
			}
			if (track.type == scn::timeline_value_type::quat && interp.kind == interp_kind::linear) {
				add(pointer, "a quat track does not interpolate linearly: use slerp");
				continue;
			}
			if (track.type != scn::timeline_value_type::quat && interp.kind == interp_kind::slerp) {
				add(pointer, std::format("slerp is only for a quat track, this one is {}", type));
				continue;
			}
			if (interp.kind == interp_kind::bezier) {
				const auto& p = interp.bezier;
				if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2]) || !std::isfinite(p[3])) {
					add(pointer, "the points of a bezier are finite numbers");
				} else if (p[0] < 0.0f || p[0] > 1.0f || p[2] < 0.0f || p[2] > 1.0f) {
					add(pointer, "x1 and x2 of a bezier are within [0, 1]");
				}
			}
		}
	}

	void check_track(const scn::timeline_desc& timeline, std::size_t index, bool duration_valid, std::vector<scn::timeline_problem>& out)
	{
		const scn::timeline_track& track = timeline.tracks[index];
		const std::string base = std::format("/tracks/{}", index);
		const auto add = [&](std::string pointer, std::string reason) {
			out.push_back({ std::move(pointer), std::move(reason), index });
		};
		if (track.times.size() > scn::k_timeline_max_keys) {
			out.push_back({ at(base, "times"), std::format("{} keys in a track: a timeline allows at most {} keys per track",
				track.times.size(), scn::k_timeline_max_keys), index, true });
			return;
		}
		for (std::size_t i = 0; i < track.target.size(); ++i) {
			if (track.target[i].empty()) add(at(base, "target", i), "a node id of the target is empty");
		}
		if (track.component.empty()) add(at(base, "component"), "the component is empty");
		if (!is_field_pointer(track.path)) add(at(base, "path"), std::format("'{}' is not a JSON pointer starting with '/'", track.path));

		if (track.times.empty()) add(at(base, "times"), "a track needs at least one key");
		for (std::size_t i = 0; i < track.times.size(); ++i) {
			const float time = track.times[i];
			if (!std::isfinite(time)) {
				add(at(base, "times", i), "a key time is a finite number");
			} else if (time < 0.0f || (duration_valid && time > timeline.duration)) {
				add(at(base, "times", i), std::format("the key time {} is outside [0, duration]", time));
			} else if (i > 0 && std::isfinite(track.times[i - 1]) && time <= track.times[i - 1]) {
				add(at(base, "times", i), "key times are strictly increasing");
			}
		}

		const std::string_view type = type_name(track.type);
		const std::string_view expected = keys_name(track.type);
		const auto check_unused = [&](std::string_view name, bool empty) {
			if (name != expected && !empty) add(at(base, name), std::format("a {} track keeps its keys in \"{}\", not in \"{}\"", type, expected, name));
		};
		check_unused("values", track.values.empty());
		check_unused("tags", track.tags.empty());
		check_unused("enums", track.enums.empty());

		const std::size_t stride = scn::stride_of(track.type);
		const std::size_t held = stride != 0 ? track.values.size() : expected == "tags" ? track.tags.size() : track.enums.size();
		const std::size_t wanted = track.times.size() * (stride != 0 ? stride : 1);
		if (held != wanted) {
			add(at(base, expected), stride > 1
				? std::format("{} numbers for {} keys: a {} key has {}", held, track.times.size(), type, stride)
				: std::format("{} entries for {} keys: one per key", held, track.times.size()));
		}
		if (stride != 0) {
			for (std::size_t i = 0; i < track.values.size(); ++i) {
				const float value = track.values[i];
				if (!std::isfinite(value)) {
					add(at(base, "values", i), "a value is a finite number");
				} else if (track.type == scn::timeline_value_type::bool_ && value != 0.0f && value != 1.0f) {
					add(at(base, "values", i), "a bool key is 0 or 1");
				}
			}
		}
		if (track.type == scn::timeline_value_type::enum_) {
			for (std::size_t i = 0; i < track.enums.size(); ++i) {
				if (track.enums[i].empty()) add(at(base, "enums", i), "an enum key names a value");
			}
		}
		check_interp(track, base, index, out);
	}
}

json::value desc::json_codec<scn::timeline_interp_list>::to_json(const scn::timeline_interp_list& interp)
{
	if (interp.segments.empty()) {
		return json::value();
	}
	if (interp.uniform && interp.segments.size() == 1) {
		return entry_json(interp.segments.front());
	}
	json::array entries;
	entries.reserve(interp.segments.size());
	for (const scn::timeline_interp& segment : interp.segments) entries.push_back(entry_json(segment));
	return json::value(std::move(entries));
}

bool desc::json_codec<scn::timeline_interp_list>::from_json(scn::timeline_interp_list& interp, const json::value& in)
{
	scn::timeline_interp_list parsed;
	if (in.is_string()) {
		parsed.uniform = true;
		parsed.segments.push_back(*entry_of(in));
	} else if (const json::array* entries = in.if_array()) {
		parsed.segments.reserve(entries->size());
		for (const json::value& entry : *entries) {
			std::optional<scn::timeline_interp> segment = entry_of(entry);
			if (!segment) return false;
			parsed.segments.push_back(std::move(*segment));
		}
	} else if (!in.is_null()) {
		return false;
	}
	interp = std::move(parsed);
	return true;
}

json::value desc::json_codec<scn::timeline_event_data>::to_json(const scn::timeline_event_data& data)
{
	return data.value;
}

bool desc::json_codec<scn::timeline_event_data>::from_json(scn::timeline_event_data& data, const json::value& in)
{
	data.value = in;
	return true;
}

std::vector<scn::timeline_problem> scn::timeline_problems(const timeline_desc& timeline)
{
	std::vector<timeline_problem> out;
	const bool duration_valid = std::isfinite(timeline.duration) && timeline.duration > 0.0f;
	if (!duration_valid) {
		out.push_back({ "/duration", std::format("the duration {} is not a finite number above 0", timeline.duration) });
	}
	if (timeline.tracks.size() > k_timeline_max_tracks) {
		out.push_back({ "/tracks", std::format("{} tracks: a timeline allows at most {} tracks", timeline.tracks.size(), k_timeline_max_tracks),
			static_cast<std::size_t>(-1), true });
	} else {
		for (std::size_t i = 0; i < timeline.tracks.size(); ++i) check_track(timeline, i, duration_valid, out);
	}
	if (timeline.events.size() > k_timeline_max_events) {
		out.push_back({ "/events", std::format("{} events: a timeline allows at most {} events", timeline.events.size(), k_timeline_max_events),
			static_cast<std::size_t>(-1), true });
		return out;
	}
	for (std::size_t i = 0; i < timeline.events.size(); ++i) {
		const timeline_marker& marker = timeline.events[i];
		if (!std::isfinite(marker.time)) {
			out.push_back({ at("/events", std::to_string(i)) + "/time", "the time of an event is a finite number" });
		} else if (marker.time < 0.0f || (duration_valid && marker.time > timeline.duration)) {
			out.push_back({ at("/events", std::to_string(i)) + "/time", std::format("the event time {} is outside [0, duration]", marker.time) });
		}
		if (marker.name.empty()) {
			out.push_back({ at("/events", std::to_string(i)) + "/name", "an event needs a name" });
		}
		if (!marker.data.value.is_null() && !marker.data.value.is_object()) {
			out.push_back({ at("/events", std::to_string(i)) + "/data", "the data of an event is a JSON object" });
		}
	}
	return out;
}

scn::timeline_interp scn::interp_of(const timeline_track& track, std::size_t segment)
{
	const std::vector<timeline_interp>& segments = track.interp.segments;
	if (track.interp.uniform && !segments.empty()) return segments.front();
	if (segment < segments.size()) return segments[segment];
	timeline_interp fallback;
	if (is_stepped(track.type)) {
		fallback.kind = timeline_interp_kind::step;
	} else if (track.type == timeline_value_type::quat) {
		fallback.kind = timeline_interp_kind::slerp;
	}
	return fallback;
}

void scn::timeline_desc::deserialize(desc::desc_system& desc_system, const json::object& object)
{
	const desc::schema_binding& schema = binding();
	for (std::size_t i = 0; i < schema.schema->fields.size(); ++i) {
		const desc::field_schema& field = schema.schema->fields[i];
		const json::value* value = object.if_contains(std::string_view{ field.key }.substr(1));
		if (!value) continue;
		desc::read_context context{ &desc_system, this };
		context.field_pointer = field.key;
		if (schema.ops[i].from_json(schema.ops[i], this, *value, context)) continue;
		// The read says which field; the check of the schema finds the value inside it ("/tracks/2/type").
		std::string pointer = field.key;
		json::object alone;
		alone.emplace(std::string_view{ field.key }.substr(1), *value);
		const desc::override_failure bad = desc::check_override_object(*schema.schema, alone, nullptr, &desc_system.schemas());
		if (bad.status == desc::override_status::bad_value && !bad.pointer.empty()) pointer = bad.pointer;
		throw res::load_error(res::diagnostic_kind::schema, pointer,
			std::format("'{}': the value does not fit {}", __type, desc::to_string(field.kind)));
	}
	const std::vector<timeline_problem> problems = timeline_problems(*this);
	for (const timeline_problem& problem : problems) {
		if (problem.over_limit) throw res::load_error(res::diagnostic_kind::schema, problem.pointer, problem.reason);
	}
	for (const timeline_problem& problem : problems) {
		res::report_load_warning(res::diagnostic_kind::schema, problem.pointer, problem.reason);
		if (problem.track < tracks.size()) tracks[problem.track].invalid = true;
	}
}
