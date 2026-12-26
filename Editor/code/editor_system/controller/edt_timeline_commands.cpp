#include "edt_timeline_commands.h"
#include "edt_data_document.h"
#include "edt_timeline_edit.h"
#include "core/edt_agent_job_result.h"
#include <snk/common/logger/engine_log.h>
#include <snk/desc/desc_describe.h>
#include <snk/desc/desc_float_text.h>
#include <snk/desc/desc_schema_ops.h>
#include <snk/editor/edt_editor_events.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_material_params_override.h>
#include <snk/scene/scn_timeline_desc.h>
#include <snk/scene/scn_timeline_fields.h>
#include <boost/json.hpp>
#include <algorithm>
#include <cmath>
#include <format>
#include <memory>
#include <optional>

namespace json = boost::json;

namespace
{
	namespace te = edt::timeline_edit;

	// What one timeline.read answers at most.
	constexpr std::size_t k_read_tracks = 100;
	constexpr std::size_t k_read_events = 100;
	constexpr std::size_t k_read_keys = 200;
	constexpr std::size_t k_read_data_bytes = 2048;

	constexpr std::string_view k_generation_needed =
		"pass `generation` as timeline.read or the last command answered it: a track, key or event number means nothing without it";

	json::value parse_schema(std::string_view text)
	{
		boost::system::error_code ec;
		json::value parsed = json::parse(text, ec);
		ASSERT_MSG(!ec, "a timeline.* schema is not JSON: {}", ec.message());
		return parsed;
	}

	cmd::result refused(std::string_view code, std::string message, std::string_view pointer = {})
	{
		cmd::result out = cmd::result::failure(std::string(code), std::move(message));
		if (!pointer.empty()) out.value = json::object{ { "pointer", pointer } };
		return out;
	}

	// Another document, or another version of it, numbers its items its own way.
	std::string generation_of(const edt::data_document& document)
	{
		return std::format("{}.{}", document.id(), document.generation());
	}

	std::size_t index_in(const json::object& args, std::string_view key)
	{
		return static_cast<std::size_t>(args.at(key).to_number<std::int64_t>());
	}

	std::vector<te::key_ref> keys_in(const json::value& list)
	{
		std::vector<te::key_ref> out;
		for (const json::value& item : list.as_array()) {
			const json::object& ref = item.as_object();
			out.push_back({ index_in(ref, "track"), index_in(ref, "key") });
		}
		return out;
	}

	float number_in(const json::object& args, std::string_view key)
	{
		return static_cast<float>(args.at(key).to_number<double>());
	}

	class timeline_commands
	{
	public:
		explicit timeline_commands(edt::timeline_command_ports ports) : m_ports(std::move(ports)) {}

		// The clip `source` names, under the path rules of desc.write; the refusal when it is none an agent may edit.
		edt::data_document* clip_of(const cmd::call& call, cmd::result& why) const
		{
			const std::string_view text{ call.args.as_object().at("source").as_string() };
			const res::tag source{ std::string(text.starts_with("res://") ? text : std::string_view{}) };
			res::resource_system* resources = m_ports.services.resources();
			const desc::desc_system* descs = m_ports.services.descs();
			if (!source.is_valid() || !source.view().ends_with(".anim.desc") || !resources || !descs) {
				why = refused(cmd::codes::invalid_args, "`source` is the res:// tag of a .anim.desc of the project", "/source");
				return nullptr;
			}
			const edt::desc_file_read read = edt::read_desc_file(*resources, *descs, m_ports.layout, source);
			if (read.missing) {
				why = refused(cmd::codes::not_found, std::format("no file '{}': desc.create makes a new clip", shown(call, text)), "/source");
				return nullptr;
			}
			if (!read.error.empty()) {
				why = refused(cmd::codes::invalid_args, shown(call, read.error), "/source");
				return nullptr;
			}
			if (!read.top_layer) {
				why = refused(cmd::codes::invalid_args, "the file belongs to a lower layer (the engine or a package), not to the project's own res/", "/source");
				return nullptr;
			}
			std::string reason;
			edt::data_document* document = m_ports.open(source, reason);
			if (!document) why = refused(cmd::codes::failed, shown(call, reason), "/source");
			return document;
		}

		cmd::result read(const cmd::call& call) const
		{
			cmd::result why;
			edt::data_document* document = clip_of(call, why);
			if (!document) return why;
			const json::value held = document->shown();
			const json::object* timeline = held.if_object();
			scn::timeline_desc clip;
			try {
				if (!timeline) return refused(cmd::codes::failed, "the file holds no timeline");
				desc::deserialize(scn::timeline_desc::binding(), &clip, *timeline);
			} catch (const std::exception&) {
				return refused(cmd::codes::failed, "the tracks of this file cannot be read: see desc.read");
			}
			const json::object& args = call.args.as_object();
			const auto from_of = [&](std::string_view key) { return args.contains(key) ? index_in(args, key) : std::size_t{ 0 }; };

			json::object out;
			out["generation"] = generation_of(*document);
			out["duration"] = desc::float_json_number(clip.duration);
			out["wrap"] = desc::enum_item_name(clip.wrap);
			out["track_count"] = clip.tracks.size();
			out["event_count"] = clip.events.size();

			const json::value* tracks_json = timeline->if_contains("tracks");
			json::array tracks;
			const std::size_t first_track = std::min(from_of("tracks_from"), clip.tracks.size());
			const std::size_t end_track = std::min(clip.tracks.size(), first_track + k_read_tracks);
			for (std::size_t i = first_track; i < end_track; ++i) {
				const scn::timeline_track& track = clip.tracks[i];
				json::array target;
				for (const std::string& id : track.target) target.emplace_back(shown(call, id));
				json::object row{ { "track", i }, { "target", std::move(target) }, { "component", shown(call, track.component) },
					{ "path", shown(call, track.path) }, { "type", desc::enum_item_name(track.type) }, { "keys", track.times.size() } };
				if (!track.times.empty()) {
					row["first"] = desc::float_json_number(track.times.front());
					row["last"] = desc::float_json_number(track.times.back());
				}
				tracks.push_back(std::move(row));
			}
			out["tracks"] = std::move(tracks);
			if (end_track < clip.tracks.size()) out["next_tracks_from"] = end_track;

			json::array events;
			const json::value* events_json = timeline->if_contains("events");
			const std::size_t first_event = std::min(from_of("events_from"), clip.events.size());
			const std::size_t end_event = std::min(clip.events.size(), first_event + k_read_events);
			for (std::size_t i = first_event; i < end_event; ++i) {
				json::object row{ { "event", i }, { "time", desc::float_json_number(clip.events[i].time) }, { "name", shown(call, clip.events[i].name) } };
				const json::array* items = events_json ? events_json->if_array() : nullptr;
				const json::object* item = items && i < items->size() ? (*items)[i].if_object() : nullptr;
				if (const json::value* data = item ? item->if_contains("data") : nullptr) {
					const std::string text = json::serialize(*data);
					if (text.size() > k_read_data_bytes) row["data_left_out_bytes"] = text.size();
					else row["data"] = shown(call, text);
				}
				events.push_back(std::move(row));
			}
			out["events"] = std::move(events);
			if (end_event < clip.events.size()) out["next_events_from"] = end_event;

			// Keys only when tracks are named: an imported clip holds thousands.
			if (const json::value* named = args.if_contains("tracks")) {
				const float from = args.contains("from") ? number_in(args, "from") : 0.0f;
				const float to = args.contains("to") ? number_in(args, "to") : clip.duration;
				const std::size_t skip = from_of("keys_from");
				json::array keys;
				std::size_t passed = 0;
				bool more = false;
				const json::array* items = tracks_json ? tracks_json->if_array() : nullptr;
				for (const json::value& number : named->as_array()) {
					const std::size_t i = static_cast<std::size_t>(number.to_number<std::int64_t>());
					if (i >= clip.tracks.size()) return refused(cmd::codes::not_found, "no such track", "/tracks");
					const scn::timeline_track& track = clip.tracks[i];
					const json::object* raw = items && i < items->size() ? (*items)[i].if_object() : nullptr;
					const std::string_view list = track.type == scn::timeline_value_type::enum_ ? "enums"
						: track.type == scn::timeline_value_type::tag ? "tags" : "values";
					const json::value* values = raw ? raw->if_contains(list) : nullptr;
					const std::size_t stride = scn::is_stepped(track.type) && track.type != scn::timeline_value_type::bool_ ? 1 : scn::stride_of(track.type);
					for (std::size_t key = 0; key < track.times.size() && !more; ++key) {
						if (track.times[key] < from || track.times[key] > to) continue;
						if (passed++ < skip) continue;
						if (keys.size() == k_read_keys) {
							more = true;
							break;
						}
						json::object row{ { "track", i }, { "key", key }, { "time", desc::float_json_number(track.times[key]) } };
						if (values && values->is_array() && (key + 1) * stride <= values->get_array().size()) {
							const json::array& all = values->get_array();
							if (stride == 1) {
								row["value"] = all[key].is_string() ? json::value(shown(call, std::string_view{ all[key].get_string() })) : all[key];
							} else {
								row["value"] = json::array(all.begin() + static_cast<std::ptrdiff_t>(key * stride),
									all.begin() + static_cast<std::ptrdiff_t>((key + 1) * stride));
							}
						}
						if (key + 1 < track.times.size()) {
							scn::timeline_interp_list one;
							one.segments = { scn::interp_of(track, key) };
							const json::value written = desc::json_codec<scn::timeline_interp_list>::to_json(one);
							row["interp"] = written.is_array() && !written.get_array().empty() ? written.get_array().front() : written;
						}
						keys.push_back(std::move(row));
					}
				}
				if (more) out["next_keys_from"] = skip + keys.size();
				out["keys"] = std::move(keys);
			}
			return cmd::result::success(std::move(out));
		}

		// One edit of the clip: the checks every changing command shares, then `edit` on a copy that goes in as one record.
		cmd::result change(const cmd::call& call, std::string_view command, bool numbered,
			const std::function<te::result(json::object&)>& edit) const
		{
			if (m_ports.locked && m_ports.locked()) return refused(cmd::codes::busy, "Play is running: stop it first");
			if (call.from.kind == cmd::origin_kind::agent && m_ports.gesture_active && m_ports.gesture_active()) {
				return refused(cmd::codes::busy, "a person is editing a value: try again when they let go");
			}
			const json::object& args = call.args.as_object();
			const json::value* generation = args.if_contains("generation");
			if (numbered && !generation) return refused(cmd::codes::invalid_args, std::string(k_generation_needed), "/generation");
			cmd::result why;
			edt::data_document* document = clip_of(call, why);
			if (!document) return why;
			if (numbered && std::string_view{ generation->as_string() } != generation_of(*document)) {
				cmd::result out = refused(cmd::codes::stale, "the clip changed since that generation: read it again", "/generation");
				out.value = json::object{ { "generation", generation_of(*document) } };
				return out;
			}
			if (!document->read_only_reason().empty()) return refused(cmd::codes::failed, shown(call, document->read_only_reason()));

			te::result result{ "the clip cannot be edited", {} };
			// What a person had pending stays a record of its own.
			document->edit_as(call.from, std::string(command), [&](json::value& held) {
				json::object* timeline = held.if_object();
				if (!timeline) return false;
				json::object copy = *timeline;
				result = edit(copy);
				if (!result) return false;
				*timeline = std::move(copy);
				return true;
			});
			if (!result) return refused(cmd::codes::invalid_args, shown(call, result.error), result.pointer);

			const std::string target{ document->source().view() };
			egLOG_INFO("agent", "{} {}", command, shown(call, target));
			if (m_ports.events && call.from.kind == cmd::origin_kind::agent) {
				m_ports.events->agent_action.emit(edt::agent_action_info{ std::string(command), target, 0, call.from.session });
			}
			json::object out{ { "generation", generation_of(*document) }, { "index", result.index } };
			if (result.shift != 0.0f) out["shift"] = desc::float_json_number(result.shift);
			return cmd::result::success(std::move(out));
		}

		cmd::result track_add(const cmd::call& call) const
		{
			const json::object& args = call.args.as_object();
			te::track_address address;
			if (const json::value* target = args.if_contains("target")) {
				for (const json::value& id : target->as_array()) address.target.emplace_back(id.as_string());
			}
			address.component = std::string_view{ args.at("component").as_string() };
			address.path = std::string_view{ args.at("path").as_string() };
			const std::string_view type_name{ args.at("type").as_string() };
			std::optional<scn::timeline_value_type> type;
			for (int i = 0; i <= static_cast<int>(scn::timeline_value_type::tag); ++i) {
				const auto candidate = static_cast<scn::timeline_value_type>(i);
				if (desc::enum_item_name(candidate) == type_name) type = candidate;
			}
			if (!type) return refused(cmd::codes::invalid_args, "no such value type", "/type");
			if (std::string why = field_problem(address, *type); !why.empty()) return refused(cmd::codes::invalid_args, shown(call, why), "/path");
			return change(call, "timeline.track.add", false, [&](json::object& timeline) {
				return te::add_track(timeline, address, *type, number_in(args, "time"), args.at("value"));
			});
		}

		// Why a bind would not take a track of this field: the rule "+ Track" offers fields by. Empty: it would.
		std::string field_problem(const te::track_address& address, scn::timeline_value_type type) const
		{
			if (address.component == "transform") {
				const bool fits = address.path == "/rotation" ? type == scn::timeline_value_type::quat
					: (address.path == "/position" || address.path == "/scale") && type == scn::timeline_value_type::vec3;
				return fits ? std::string{} : "transform has /position and /scale (vec3) and /rotation (quat)";
			}
			if (address.component == scn::material_pseudo_component) {
				const auto param = scn::material_param_of(address.path);
				return param && param->type == type ? std::string{} : "material has /uniforms/albedo and /uniforms/emissive (color), "
					"/uniforms/shininess and /uniforms/alpha_cutoff (float)";
			}
			const auto contexts = m_ports.services.ctx_manager.lock();
			const scn::component_catalog* catalog = contexts && contexts->game_layer() ? &contexts->game_layer()->catalog() : nullptr;
			return scn::check_timeline_field(catalog, address.component, address.path, type, m_ports.services.descs() != nullptr).reason;
		}

		cmd::result clip_set(const cmd::call& call) const
		{
			const json::object& args = call.args.as_object();
			if (!args.contains("duration") && !args.contains("wrap")) {
				return refused(cmd::codes::invalid_args, "pass `duration`, `wrap` or both");
			}
			std::optional<scn::timeline_wrap> wrap;
			if (const json::value* given = args.if_contains("wrap")) {
				for (const auto candidate : { scn::timeline_wrap::once, scn::timeline_wrap::loop, scn::timeline_wrap::ping_pong }) {
					if (desc::enum_item_name(candidate) == std::string_view{ given->as_string() }) wrap = candidate;
				}
				if (!wrap) return refused(cmd::codes::invalid_args, "wrap is once, loop or ping_pong", "/wrap");
			}
			return change(call, "timeline.clip.set", false, [&](json::object& timeline) {
				te::result out;
				if (args.contains("duration")) out = te::set_duration(timeline, number_in(args, "duration"));
				if (out && wrap) out = te::set_wrap(timeline, *wrap);
				return out;
			});
		}

	private:
		std::string shown(const cmd::call& call, std::string_view text) const
		{
			return edt::agent_shown_text(m_ports.log_filter, text, call.from);
		}

		edt::timeline_command_ports m_ports;
	};
}

std::vector<edt::registration> edt::register_timeline_commands(cmd::command_registry& commands, timeline_command_ports ports)
{
	const auto impl = std::make_shared<timeline_commands>(std::move(ports));
	std::vector<registration> out;
	const auto add = [&](std::string id, std::string summary, std::string_view args, bool mutates,
		std::function<cmd::result(const cmd::call&)> invoke) {
		cmd::command_desc desc;
		desc.id = std::move(id);
		desc.summary = std::move(summary);
		desc.args_schema = parse_schema(args);
		desc.result_schema = parse_schema(R"json({"type":"object","properties":{"generation":{"type":"string"}},"required":["generation"]})json");
		desc.mutates = mutates;
		desc.category = mutates ? cmd::agent_category::scene_edit : cmd::agent_category::read;
		desc.invoke = std::move(invoke);
		registration added = commands.add(std::move(desc));
		if (added.active()) out.push_back(std::move(added));
	};
	const auto edit = [impl](std::string_view command, bool numbered, std::function<te::result(json::object&, const json::object&)> operation) {
		return [impl, command = std::string(command), numbered, operation = std::move(operation)](const cmd::call& call) {
			return impl->change(call, command, numbered, [&](json::object& timeline) { return operation(timeline, call.args.as_object()); });
		};
	};
	const std::string saved = " Edits the open document (opened quietly when it is not): one record of its undo history; nothing is saved (file.save_all).";
	const std::string numbers = " `generation` is required: as timeline.read or the last command answered it.";

	add("timeline.read", "Read a timeline clip (.anim.desc) with its unsaved edits: duration, wrap, a summary of tracks and events; "
		"the keys of the tracks named in `tracks`, within [from, to]. Answers are cut at 100 tracks, 100 events and 200 keys (next_*_from).",
		R"json({"type":"object","properties":{"source":{"type":"string","minLength":1},"tracks":{"type":"array","items":{"type":"integer","minimum":0}},
			"from":{"type":"number"},"to":{"type":"number"},"tracks_from":{"type":"integer","minimum":0},"events_from":{"type":"integer","minimum":0},
			"keys_from":{"type":"integer","minimum":0}},"required":["source"],"additionalProperties":false})json",
		false, [impl](const cmd::call& call) { return impl->read(call); });
	add("timeline.track.add", "Add a track with its first key: a field of the node at `target` (node ids under the player; none: its own node)." + saved,
		R"json({"type":"object","properties":{"source":{"type":"string","minLength":1},"target":{"type":"array","items":{"type":"string","minLength":1}},
			"component":{"type":"string","minLength":1},"path":{"type":"string","minLength":1},"type":{"type":"string"},"time":{"type":"number"},
			"value":{},"generation":{"type":"string"}},"required":["source","component","path","type","time","value"],"additionalProperties":false})json",
		true, [impl](const cmd::call& call) { return impl->track_add(call); });
	add("timeline.track.remove", "Remove a track." + numbers + saved,
		R"json({"type":"object","properties":{"source":{"type":"string","minLength":1},"track":{"type":"integer","minimum":0},
			"generation":{"type":"string"}},"required":["source","track"],"additionalProperties":false})json",
		true, edit("timeline.track.remove", true, [](json::object& timeline, const json::object& args) {
			return te::remove_track(timeline, index_in(args, "track"));
		}));
	add("timeline.key.set", "Add a key to a track, or give the key at `time` the value (quat: w, x, y, z)." + numbers + saved,
		R"json({"type":"object","properties":{"source":{"type":"string","minLength":1},"track":{"type":"integer","minimum":0},
			"time":{"type":"number"},"value":{},"generation":{"type":"string"}},"required":["source","track","time","value"],"additionalProperties":false})json",
		true, edit("timeline.key.set", true, [](json::object& timeline, const json::object& args) {
			return te::set_key(timeline, index_in(args, "track"), number_in(args, "time"), args.at("value"));
		}));
	add("timeline.key.move", "Move keys together by `shift` seconds; the answer's `shift` is how far they went after the stops." + numbers + saved,
		R"json({"type":"object","properties":{"source":{"type":"string","minLength":1},"shift":{"type":"number"},"generation":{"type":"string"},
			"keys":{"type":"array","items":{"type":"object","properties":{"track":{"type":"integer","minimum":0},"key":{"type":"integer","minimum":0}},
			"required":["track","key"],"additionalProperties":false}}},"required":["source","keys","shift"],"additionalProperties":false})json",
		true, edit("timeline.key.move", true, [](json::object& timeline, const json::object& args) {
			return te::move_keys(timeline, keys_in(args.at("keys")), number_in(args, "shift"));
		}));
	add("timeline.key.remove", "Remove keys; a track keeps at least one." + numbers + saved,
		R"json({"type":"object","properties":{"source":{"type":"string","minLength":1},"generation":{"type":"string"},
			"keys":{"type":"array","items":{"type":"object","properties":{"track":{"type":"integer","minimum":0},"key":{"type":"integer","minimum":0}},
			"required":["track","key"],"additionalProperties":false}}},"required":["source","keys"],"additionalProperties":false})json",
		true, edit("timeline.key.remove", true, [](json::object& timeline, const json::object& args) {
			return te::remove_keys(timeline, keys_in(args.at("keys")));
		}));
	add("timeline.interp.set", "Give segments one interpolation (a name, or {\"bezier\": [x1, y1, x2, y2]}); a segment is named by the key it starts at." + numbers + saved,
		R"json({"type":"object","properties":{"source":{"type":"string","minLength":1},"interp":{},"generation":{"type":"string"},
			"segments":{"type":"array","items":{"type":"object","properties":{"track":{"type":"integer","minimum":0},"key":{"type":"integer","minimum":0}},
			"required":["track","key"],"additionalProperties":false}}},"required":["source","segments","interp"],"additionalProperties":false})json",
		true, edit("timeline.interp.set", true, [](json::object& timeline, const json::object& args) {
			return te::set_interps(timeline, keys_in(args.at("segments")), args.at("interp"));
		}));
	add("timeline.event.set", "Add an event, or with `event` change that one (`generation` then required). Without `data` it has none." + saved,
		R"json({"type":"object","properties":{"source":{"type":"string","minLength":1},"event":{"type":"integer","minimum":0},
			"time":{"type":"number"},"name":{"type":"string"},"data":{},"generation":{"type":"string"}},
			"required":["source","time","name"],"additionalProperties":false})json",
		true, [impl](const cmd::call& call) {
			const json::object& args = call.args.as_object();
			return impl->change(call, "timeline.event.set", args.contains("event"), [&](json::object& timeline) {
				const json::value* data = args.if_contains("data");
				const json::value kept = data ? *data : json::value();
				const std::string_view name{ args.at("name").as_string() };
				return args.contains("event") ? te::set_event(timeline, index_in(args, "event"), number_in(args, "time"), name, kept)
					: te::add_event(timeline, number_in(args, "time"), name, kept);
			});
		});
	add("timeline.event.remove", "Remove an event." + numbers + saved,
		R"json({"type":"object","properties":{"source":{"type":"string","minLength":1},"event":{"type":"integer","minimum":0},
			"generation":{"type":"string"}},"required":["source","event"],"additionalProperties":false})json",
		true, edit("timeline.event.remove", true, [](json::object& timeline, const json::object& args) {
			return te::remove_event(timeline, index_in(args, "event"));
		}));
	add("timeline.clip.set", "Set the duration and/or wrap of a clip." + saved,
		R"json({"type":"object","properties":{"source":{"type":"string","minLength":1},"duration":{"type":"number"},"wrap":{"type":"string"},
			"generation":{"type":"string"}},"required":["source"],"additionalProperties":false})json",
		true, [impl](const cmd::call& call) { return impl->clip_set(call); });
	return out;
}
