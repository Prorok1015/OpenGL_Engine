#include "edt_timeline_commands.h"
#include "edt_imported_clip.h"
#include "edt_data_document.h"
#include "edt_timeline_edit.h"
#include "core/edt_agent_job_result.h"
#include <snk/command/cmd_json_schema.h>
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
	// Of the rows of all three lists together; one row always goes, so a page is never empty.
	constexpr std::size_t k_read_bytes = 64 * 1024;
	constexpr std::size_t k_read_text_bytes = 512;
	constexpr std::size_t k_read_target_ids = 64;
	// The data of one event asked for by itself.
	constexpr std::size_t k_read_one_data_bytes = 256 * 1024;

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

	// A number past what an index can be names no item.
	std::size_t index_of(const json::value& value)
	{
		const std::optional<std::int64_t> number = cmd::json_schema::integer_of(value);
		return number && *number >= 0 ? static_cast<std::size_t>(*number) : static_cast<std::size_t>(-1);
	}

	std::size_t index_in(const json::object& args, std::string_view key)
	{
		return index_of(args.at(key));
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

	// Cut at the start of a UTF-8 sequence.
	std::string_view short_text(std::string_view text)
	{
		if (text.size() <= k_read_text_bytes) return text;
		std::size_t end = k_read_text_bytes;
		while (end > 0 && (static_cast<unsigned char>(text[end]) & 0xc0) == 0x80) --end;
		return text.substr(0, end);
	}

	// The rows of a read, counted against its byte limit.
	struct read_budget
	{
		std::size_t used = 0;

		bool take(json::array& rows, json::object row)
		{
			const std::size_t size = json::serialize(row).size();
			if (!rows.empty() && used + size > k_read_bytes) return false;
			used += size;
			rows.push_back(std::move(row));
			return true;
		}
	};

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
			if (!document) {
				why = refused(cmd::codes::failed, shown(call, reason), "/source");
			} else if (document->type() != "timeline_desc") {
				why = refused(cmd::codes::invalid_args, "the file is no timeline clip (its __type is not timeline_desc)", "/source");
				return nullptr;
			}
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
			if (document->imported_from().is_valid()) out["imported_from"] = shown(call, std::string{ document->imported_from().view() });
			out["duration"] = desc::float_json_number(clip.duration);
			out["wrap"] = desc::enum_item_name(clip.wrap);
			out["track_count"] = clip.tracks.size();
			out["event_count"] = clip.events.size();

			const json::value* tracks_json = timeline->if_contains("tracks");
			const json::value* events_json = timeline->if_contains("events");
			const auto event_row = [&](std::size_t i, std::size_t data_limit) {
				json::object row{ { "event", i }, { "time", desc::float_json_number(clip.events[i].time) },
					{ "name", shown_short(call, clip.events[i].name) } };
				const json::array* items = events_json ? events_json->if_array() : nullptr;
				const json::object* item = items && i < items->size() ? (*items)[i].if_object() : nullptr;
				if (const json::value* data = item ? item->if_contains("data") : nullptr) {
					const std::size_t size = json::serialize(*data).size();
					if (size > data_limit) row["data_left_out_bytes"] = size;
					else row["data"] = shown_value(call, *data);
				}
				return row;
			};
			if (args.contains("event")) {
				const std::size_t one = index_in(args, "event");
				if (one >= clip.events.size()) return refused(cmd::codes::not_found, "no such event", "/event");
				out["events"] = json::array{ event_row(one, k_read_one_data_bytes) };
				out["tracks"] = json::array{};
				return cmd::result::success(std::move(out));
			}

			read_budget budget;
			json::array tracks;
			std::size_t track = std::min(from_of("tracks_from"), clip.tracks.size());
			for (const std::size_t end = std::min(clip.tracks.size(), track + k_read_tracks); track < end; ++track) {
				const scn::timeline_track& held = clip.tracks[track];
				json::array target;
				for (std::size_t i = 0; i < std::min(held.target.size(), k_read_target_ids); ++i) target.emplace_back(shown_short(call, held.target[i]));
				json::object row{ { "track", track }, { "target", std::move(target) }, { "component", shown_short(call, held.component) },
					{ "path", shown_short(call, held.path) }, { "type", desc::enum_item_name(held.type) }, { "keys", held.times.size() } };
				if (!held.times.empty()) {
					row["first"] = desc::float_json_number(held.times.front());
					row["last"] = desc::float_json_number(held.times.back());
				}
				if (!budget.take(tracks, std::move(row))) break;
			}
			out["tracks"] = std::move(tracks);
			if (track < clip.tracks.size()) out["next_tracks_from"] = track;

			json::array events;
			std::size_t event = std::min(from_of("events_from"), clip.events.size());
			for (const std::size_t end = std::min(clip.events.size(), event + k_read_events); event < end; ++event) {
				if (!budget.take(events, event_row(event, k_read_data_bytes))) break;
			}
			out["events"] = std::move(events);
			if (event < clip.events.size()) out["next_events_from"] = event;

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
					const std::size_t i = index_of(number);
					if (i >= clip.tracks.size()) return refused(cmd::codes::not_found, "no such track", "/tracks");
					const scn::timeline_track& held = clip.tracks[i];
					const json::object* raw = items && i < items->size() ? (*items)[i].if_object() : nullptr;
					const std::string_view list = held.type == scn::timeline_value_type::enum_ ? "enums"
						: held.type == scn::timeline_value_type::tag ? "tags" : "values";
					const json::value* values = raw ? raw->if_contains(list) : nullptr;
					const std::size_t stride = scn::is_stepped(held.type) && held.type != scn::timeline_value_type::bool_ ? 1 : scn::stride_of(held.type);
					for (std::size_t key = 0; key < held.times.size() && !more; ++key) {
						if (held.times[key] < from || held.times[key] > to) continue;
						if (passed++ < skip) continue;
						json::object row{ { "track", i }, { "key", key }, { "time", desc::float_json_number(held.times[key]) } };
						if (values && values->is_array() && (key + 1) * stride <= values->get_array().size()) {
							const json::array& all = values->get_array();
							if (stride == 1) {
								row["value"] = shown_value(call, all[key]);
							} else {
								json::array value;
								for (std::size_t at = key * stride; at < (key + 1) * stride; ++at) value.push_back(shown_value(call, all[at]));
								row["value"] = std::move(value);
							}
						}
						if (key + 1 < held.times.size()) {
							scn::timeline_interp_list one;
							one.segments = { scn::interp_of(held, key) };
							const json::value written = desc::json_codec<scn::timeline_interp_list>::to_json(one);
							row["interp"] = shown_value(call, written.is_array() && !written.get_array().empty() ? written.get_array().front() : written);
						}
						more = keys.size() == k_read_keys || !budget.take(keys, std::move(row));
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
			if (generation && std::string_view{ generation->as_string() } != generation_of(*document)) {
				cmd::result out = refused(cmd::codes::stale, "the clip changed since that generation: read it again", "/generation");
				out.value = json::object{ { "generation", generation_of(*document) } };
				return out;
			}
			if (call.from.kind == cmd::origin_kind::agent && m_ports.person_is_typing && m_ports.person_is_typing(*document)) {
				return refused(cmd::codes::busy, "a person is typing into an event of this clip: try again when they are done");
			}
			if (!document->read_only_reason().empty()) return refused(cmd::codes::failed, shown(call, document->read_only_reason()));
			if (document->imported_from().is_valid()) {
				return refused(cmd::codes::failed, shown(call, edt::imported_clip_reason(document->imported_from())));
			}

			te::result result{ "the clip cannot be edited", {} };
			// What a person had pending stays a record of its own.
			const auto apply = [&] {
				return document->edit_as(call.from, std::string(command), [&](json::value& held) {
					json::object* timeline = held.if_object();
					if (!timeline) return false;
					json::object copy = *timeline;
					result = edit(copy);
					if (!result) return false;
					*timeline = std::move(copy);
					return true;
				});
			};
			const bool changed = m_ports.session_edit ? m_ports.session_edit(*document, call.from, apply) : apply();
			if (!result) return refused(cmd::codes::invalid_args, shown(call, result.error), result.pointer);
			if (!changed) {
				return cmd::result::success(json::object{ { "generation", generation_of(*document) }, { "index", result.index }, { "unchanged", true } });
			}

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

		std::string shown_short(const cmd::call& call, std::string_view text) const
		{
			return std::string(short_text(shown(call, text))) + (text.size() > k_read_text_bytes ? "..." : "");
		}

		// Every string of a value of the file, its keys included.
		json::value shown_value(const cmd::call& call, const json::value& value) const
		{
			if (value.is_string()) return json::value(shown(call, std::string_view{ value.get_string() }));
			if (const json::array* items = value.if_array()) {
				json::array out;
				for (const json::value& item : *items) out.push_back(shown_value(call, item));
				return out;
			}
			if (const json::object* object = value.if_object()) {
				json::object out;
				for (const auto& member : *object) {
					out[shown(call, std::string_view{ member.key().data(), member.key().size() })] = shown_value(call, member.value());
				}
				return out;
			}
			return value;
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
	const std::string saved = " Edits the open document (opened quietly when it is not): one record of its undo history; nothing is saved (file.save_all). (timeline.preview shows the saved file, not these unsaved edits.)";
	const std::string numbers = " `generation` is required: as timeline.read or the last command answered it.";

	add("timeline.read", "Read a timeline clip (.anim.desc) with its unsaved edits: duration, wrap, a summary of tracks and events; "
		"the keys of the tracks named in `tracks`, within [from, to]. Answers are cut at 100 tracks, 100 events, 200 keys and 64 KiB "
		"(next_*_from). `event` answers that one event with its whole data.",
		R"json({"type":"object","properties":{"source":{"type":"string","minLength":1},"tracks":{"type":"array","items":{"type":"integer","minimum":0}},
			"from":{"type":"number"},"to":{"type":"number"},"tracks_from":{"type":"integer","minimum":0},"events_from":{"type":"integer","minimum":0},
			"keys_from":{"type":"integer","minimum":0},"event":{"type":"integer","minimum":0}},"required":["source"],"additionalProperties":false})json",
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
	add("timeline.event.set", "Add an event, or with `event` change that one (`generation` then required). `data` is a JSON object; left out, a changed event keeps "
		"its data; null takes it away." + saved,
		R"json({"type":"object","properties":{"source":{"type":"string","minLength":1},"event":{"type":"integer","minimum":0},
			"time":{"type":"number"},"name":{"type":"string"},"data":{},"generation":{"type":"string"}},
			"required":["source","time","name"],"additionalProperties":false})json",
		true, [impl](const cmd::call& call) {
			const json::object& args = call.args.as_object();
			return impl->change(call, "timeline.event.set", args.contains("event"), [&](json::object& timeline) {
				const json::value* data = args.if_contains("data");
				json::value kept = data ? *data : json::value();
				if (!data && args.contains("event")) {
					const json::value* events = timeline.if_contains("events");
					const std::size_t at = index_in(args, "event");
					if (events && events->is_array() && at < events->get_array().size() && events->get_array()[at].is_object()) {
						if (const json::value* held = events->get_array()[at].get_object().if_contains("data")) kept = *held;
					}
				}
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
