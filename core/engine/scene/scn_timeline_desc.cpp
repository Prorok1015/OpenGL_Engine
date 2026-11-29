#include <snk/scene/scn_timeline_desc.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <format>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>
#include <snk/desc/desc_json_ops.h>
#include <snk/desc/desc_schema_ops.h>
#include <snk/desc/desc_system.h>
#include <snk/resource/res_diagnostics.h>

namespace {
	using interp_kind = scn::timeline_interp_kind;
	constexpr std::size_t npos = static_cast<std::size_t>(-1);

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

	json::value entry_json(const scn::timeline_interp& interp)
	{
		if (interp.kind == interp_kind::unsupported) {
			return json::value(std::string_view{ interp.name });
		}
		if (interp.kind == interp_kind::bezier) {
			// As every f32 of a desc is written (value_to_json): the double of the float.
			json::array points;
			points.reserve(4);
			for (const float point : interp.bezier) points.push_back(static_cast<double>(point));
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

	// How many entries a list field of a timeline, a track or an event may hold.
	std::size_t list_limit(std::string_view field)
	{
		if (field == "tracks") return scn::k_timeline_max_tracks;
		if (field == "events") return scn::k_timeline_max_events;
		if (field == "values") return scn::k_timeline_max_values;
		return scn::k_timeline_max_keys;
	}

	std::string over_limit_reason(std::string_view field, std::size_t size)
	{
		return std::format("{} entries in \"{}\": a timeline allows at most {} there", size, field, list_limit(field));
	}

	struct found_problem
	{
		std::string pointer;
		std::string reason;
		bool refuses_file = false;
	};

	using maybe_problem = std::optional<found_problem>;

	maybe_problem problem(std::string pointer, std::string reason)
	{
		return found_problem{ std::move(pointer), std::move(reason) };
	}

	maybe_problem check_interp(const scn::timeline_track& track, std::string_view base)
	{
		const std::vector<scn::timeline_interp>& segments = track.interp.segments;
		const std::size_t needed = track.times.empty() ? 0 : track.times.size() - 1;
		if (!track.interp.uniform && !segments.empty() && segments.size() != needed) {
			return problem(at(base, "interp"), std::format("{} entries for {} segments: one entry per segment, or one string for all of them",
				segments.size(), needed));
		}
		const std::string_view type = type_name(track.type);
		for (std::size_t i = 0; i < segments.size(); ++i) {
			const scn::timeline_interp& interp = segments[i];
			const std::string pointer = track.interp.uniform ? at(base, "interp") : at(base, "interp", i);
			if (interp.kind == interp_kind::unsupported) {
				return problem(pointer, interp.name == "hermite" ? std::string{ "hermite interpolation is not supported in v1" }
					: std::format("unknown interpolation '{}'", interp.name));
			}
			if (scn::is_stepped(track.type) && interp.kind != interp_kind::step) {
				return problem(pointer, std::format("a {} track interpolates only by step", type));
			}
			if (track.type == scn::timeline_value_type::quat && interp.kind == interp_kind::linear) {
				return problem(pointer, "a quat track does not interpolate linearly: use slerp");
			}
			if (track.type != scn::timeline_value_type::quat && interp.kind == interp_kind::slerp) {
				return problem(pointer, std::format("slerp is only for a quat track, this one is {}", type));
			}
			if (interp.kind == interp_kind::bezier) {
				const auto& p = interp.bezier;
				if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2]) || !std::isfinite(p[3])) {
					return problem(pointer, "the points of a bezier are finite numbers");
				}
				if (p[0] < 0.0f || p[0] > 1.0f || p[2] < 0.0f || p[2] > 1.0f) {
					return problem(pointer, "x1 and x2 of a bezier are within [0, 1]");
				}
			}
		}
		return std::nullopt;
	}

	// The first problem of one track; a list over its limit refuses the file.
	maybe_problem check_track(const scn::timeline_desc& timeline, std::size_t index, bool duration_valid)
	{
		const scn::timeline_track& track = timeline.tracks[index];
		const std::string base = std::format("/tracks/{}", index);
		const std::pair<std::string_view, std::size_t> lists[] = { { "target", track.target.size() }, { "times", track.times.size() },
			{ "values", track.values.size() }, { "tags", track.tags.size() }, { "enums", track.enums.size() },
			{ "interp", track.interp.segments.size() } };
		for (const auto& [name, size] : lists) {
			if (size > list_limit(name)) return found_problem{ at(base, name), over_limit_reason(name, size), true };
		}
		for (std::size_t i = 0; i < track.target.size(); ++i) {
			if (track.target[i].empty()) return problem(at(base, "target", i), "a node id of the target is empty");
		}
		if (track.component.empty()) return problem(at(base, "component"), "the component is empty");
		if (!is_field_pointer(track.path)) return problem(at(base, "path"), std::format("'{}' is not a JSON pointer starting with '/'", track.path));

		if (track.times.empty()) return problem(at(base, "times"), "a track needs at least one key");
		for (std::size_t i = 0; i < track.times.size(); ++i) {
			const float time = track.times[i];
			if (!std::isfinite(time)) return problem(at(base, "times", i), "a key time is a finite number");
			if (time < 0.0f || (duration_valid && time > timeline.duration)) {
				return problem(at(base, "times", i), std::format("the key time {} is outside [0, duration]", time));
			}
			if (i > 0 && time <= track.times[i - 1]) return problem(at(base, "times", i), "key times are strictly increasing");
		}

		const std::string_view type = type_name(track.type);
		const std::string_view expected = keys_name(track.type);
		const std::pair<std::string_view, bool> stores[] = { { "values", track.values.empty() }, { "tags", track.tags.empty() },
			{ "enums", track.enums.empty() } };
		for (const auto& [name, empty] : stores) {
			if (name != expected && !empty) {
				return problem(at(base, name), std::format("a {} track keeps its keys in \"{}\", not in \"{}\"", type, expected, name));
			}
		}

		const std::size_t stride = scn::stride_of(track.type);
		const std::size_t held = stride != 0 ? track.values.size() : expected == "tags" ? track.tags.size() : track.enums.size();
		const std::size_t wanted = track.times.size() * (stride != 0 ? stride : 1);
		if (held != wanted) {
			return problem(at(base, expected), stride > 1
				? std::format("{} numbers for {} keys: a {} key has {}", held, track.times.size(), type, stride)
				: std::format("{} entries for {} keys: one per key", held, track.times.size()));
		}
		if (stride != 0) {
			for (std::size_t i = 0; i < track.values.size(); ++i) {
				const float value = track.values[i];
				if (!std::isfinite(value)) return problem(at(base, "values", i), "a value is a finite number");
				if (track.type == scn::timeline_value_type::bool_ && value != 0.0f && value != 1.0f) {
					return problem(at(base, "values", i), "a bool key is 0 or 1");
				}
			}
		}
		if (track.type == scn::timeline_value_type::quat) {
			for (std::size_t i = 0; i + 4 <= track.values.size(); i += 4) {
				const float* q = track.values.data() + i;
				// Scaled by the largest component, so that keys near 1e20 neither overflow the square nor pass as length 0.
				const float largest = (std::max)({ std::fabs(q[0]), std::fabs(q[1]), std::fabs(q[2]), std::fabs(q[3]) });
				if (!(largest > 0.0f)) return problem(at(base, "values", i), "a quat key of length 0 is no rotation");
				float squared = 0.0f;
				for (std::size_t k = 0; k < 4; ++k) squared += (q[k] / largest) * (q[k] / largest);
				const float length_squared = squared * largest * largest;
				if (!std::isfinite(length_squared)) return problem(at(base, "values", i), "a quat key is too long to be a rotation");
				if (length_squared < 1.0e-12f) return problem(at(base, "values", i), "a quat key of length 0 is no rotation");
			}
		}
		if (track.type == scn::timeline_value_type::enum_) {
			for (std::size_t i = 0; i < track.enums.size(); ++i) {
				if (track.enums[i].empty()) return problem(at(base, "enums", i), "an enum key names a value");
			}
		}
		return check_interp(track, base);
	}

	maybe_problem check_event(const scn::timeline_desc& timeline, std::size_t index, bool duration_valid)
	{
		const scn::timeline_marker& marker = timeline.events[index];
		const std::string base = std::format("/events/{}", index);
		if (!std::isfinite(marker.time)) return problem(at(base, "time"), "the time of an event is a finite number");
		if (marker.time < 0.0f || (duration_valid && marker.time > timeline.duration)) {
			return problem(at(base, "time"), std::format("the event time {} is outside [0, duration]", marker.time));
		}
		if (marker.name.empty()) return problem(at(base, "name"), "an event needs a name");
		if (!marker.data.value.is_null() && !marker.data.value.is_object()) return problem(at(base, "data"), "the data of an event is a JSON object");
		return std::nullopt;
	}

	const desc::enum_schema* enumeration_of(const desc::field_ops& ops)
	{
		if (ops.enumeration) return ops.enumeration.get();
		return ops.element_ops ? ops.element_ops->enumeration.get() : nullptr;
	}

	// Whether a custom field of the timeline's types holds what its codec reads: any JSON for an event's data.
	bool custom_fits(std::string_view field, const json::value& value)
	{
		if (field != "interp") return true;
		scn::timeline_interp_list parsed;
		return desc::json_codec<scn::timeline_interp_list>::from_json(parsed, value);
	}

	constexpr std::size_t k_unknown_keys_reported = 16;

	struct shape_result
	{
		std::vector<std::string> unknown;
		std::size_t unknown_count = 0;
		std::optional<found_problem> refusal;
	};

	// The JSON against the schema of `binding`, before anything is read: a list over its limit or a value of the wrong shape
	// at any depth is the refusal (its full pointer), a key no field reads goes to `unknown`. The schema reader would keep a
	// nested value that does not fit at its default with a warning, and quietly drop an unknown key.
	void check_shape(const desc::schema_binding& binding, const json::object& object, const std::string& at_pointer, bool top,
		shape_result& out)
	{
		const std::vector<desc::field_schema>& fields = binding.schema->fields;
		for (const auto& member : object) {
			if (out.refusal) return;
			const std::string_view key{ member.key().data(), member.key().size() };
			if (top && key.starts_with("__")) continue;
			const std::string where = at_pointer + "/" + res::json_pointer_token(key);
			std::size_t i = 0;
			while (i < fields.size() && std::string_view{ fields[i].key }.substr(1) != key) ++i;
			if (i == fields.size()) {
				if (out.unknown.size() < k_unknown_keys_reported) out.unknown.push_back(where);
				++out.unknown_count;
				continue;
			}
			const desc::field_schema& field = fields[i];
			const desc::field_ops& ops = binding.ops[i];
			const json::value& value = member.value();
			if (const json::array* items = value.if_array(); items && items->size() > list_limit(field.name)) {
				out.refusal = found_problem{ where, over_limit_reason(field.name, items->size()), true };
				return;
			}
			if (ops.kind == desc::field_kind::array && ops.element == desc::field_kind::structure && ops.element_ops && ops.element_ops->nested) {
				const json::array* items = value.if_array();
				if (!items) {
					out.refusal = found_problem{ where, std::format("\"{}\" is a list of objects", field.name), true };
					return;
				}
				for (std::size_t j = 0; j < items->size(); ++j) {
					const std::string item_at = std::format("{}/{}", where, j);
					const json::object* item = (*items)[j].if_object();
					if (!item) {
						out.refusal = found_problem{ item_at, "an entry of the list is an object", true };
						return;
					}
					check_shape(*ops.element_ops->nested, *item, item_at, false, out);
					if (out.refusal) return;
				}
				continue;
			}
			const bool fits = ops.kind == desc::field_kind::custom ? custom_fits(field.name, value)
				: desc::json_fits(ops.kind, ops.element, enumeration_of(ops), value, ops.accepts_null);
			if (!fits) {
				out.refusal = found_problem{ where, std::format("the value does not fit \"{}\" ({})", field.name, desc::to_string(ops.kind)), true };
				return;
			}
		}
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
		out.push_back({ "/duration", std::format("the duration {} is not a finite number above 0", timeline.duration), npos, npos, true });
	}
	if (timeline.tracks.size() > k_timeline_max_tracks) {
		out.push_back({ "/tracks", over_limit_reason("tracks", timeline.tracks.size()), npos, npos, true });
	} else {
		std::map<std::tuple<std::vector<std::string>, std::string, std::string>, std::size_t> addresses;
		for (std::size_t i = 0; i < timeline.tracks.size(); ++i) {
			const timeline_track& track = timeline.tracks[i];
			maybe_problem found = check_track(timeline, i, duration_valid);
			if (!found) {
				const auto [first, added] = addresses.try_emplace(std::make_tuple(track.target, track.component, track.path), i);
				if (!added) {
					found = problem(std::format("/tracks/{}", i),
						std::format("the same target, component and path as /tracks/{}: only the first of them plays", first->second));
				}
			}
			if (found) out.push_back({ std::move(found->pointer), std::move(found->reason), i, npos, found->refuses_file });
		}
	}
	if (timeline.events.size() > k_timeline_max_events) {
		out.push_back({ "/events", over_limit_reason("events", timeline.events.size()), npos, npos, true });
		return out;
	}
	for (std::size_t i = 0; i < timeline.events.size(); ++i) {
		if (maybe_problem found = check_event(timeline, i, duration_valid)) {
			out.push_back({ std::move(found->pointer), std::move(found->reason), npos, i });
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
	shape_result shape;
	check_shape(schema, object, std::string{}, true, shape);
	if (shape.refusal) {
		throw res::load_error(res::diagnostic_kind::schema, shape.refusal->pointer, shape.refusal->reason);
	}
	for (const std::string& pointer : shape.unknown) {
		res::report_load_warning(res::diagnostic_kind::schema, pointer, "no field of a timeline reads this key: it is ignored, and a save leaves it out");
	}
	if (shape.unknown_count > shape.unknown.size()) {
		res::report_load_warning(res::diagnostic_kind::schema, "", std::format("{} more keys no field of a timeline reads are ignored ({} in all)",
			shape.unknown_count - shape.unknown.size(), shape.unknown_count));
	}
	for (std::size_t i = 0; i < schema.schema->fields.size(); ++i) {
		const desc::field_schema& field = schema.schema->fields[i];
		const json::value* value = object.if_contains(std::string_view{ field.key }.substr(1));
		if (!value) continue;
		desc::read_context context{ &desc_system, this };
		context.field_pointer = field.key;
		if (!schema.ops[i].from_json(schema.ops[i], this, *value, context)) {
			throw res::load_error(res::diagnostic_kind::schema, field.key, std::format("'{}': the value does not fit {}", __type, desc::to_string(field.kind)));
		}
	}
	// A parent's copy came with its own marks: the check below decides them again for what this file makes of it.
	for (timeline_track& track : tracks) track.invalid = false;
	for (timeline_marker& marker : events) marker.invalid = false;
	const std::vector<timeline_problem> problems = timeline_problems(*this);
	for (const timeline_problem& problem : problems) {
		if (problem.refuses_file) throw res::load_error(res::diagnostic_kind::schema, problem.pointer, problem.reason);
	}
	for (const timeline_problem& problem : problems) {
		res::report_load_warning(res::diagnostic_kind::schema, problem.pointer, problem.reason);
		if (problem.track < tracks.size()) tracks[problem.track].invalid = true;
		if (problem.event < events.size()) events[problem.event].invalid = true;
	}
}
