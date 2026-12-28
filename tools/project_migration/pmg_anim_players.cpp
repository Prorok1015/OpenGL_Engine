#include "pmg_anim_players.h"
#include <snk/project_migration/pmg_apply.h>
#include <snk/desc/desc_node_id.h>
#include <snk/model_codec/res_reference.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <format>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace json = boost::json;
using namespace prj::migration;
using namespace prj::migration::anim;

namespace
{
	constexpr int k_max_depth = 128;
	constexpr std::string_view k_advice = "Add a timeline_player_desc to the node and choose its clip in the Inspector";

	std::string token(std::string_view key)
	{
		std::string out;
		for (const char c : key) {
			if (c == '~') out += "~0";
			else if (c == '/') out += "~1";
			else out += c;
		}
		return out;
	}

	std::string_view parent_of(std::string_view pointer)
	{
		return pointer.substr(0, pointer.rfind('/'));
	}

	bool is_number_list(const json::array& list)
	{
		return !list.empty() && list.front().is_number();
	}

	bool may_refer(const json::value& value)
	{
		if (value.is_string()) {
			const std::string_view text = value.as_string();
			return text.ends_with(".desc") && !text.ends_with(".geom.desc") && !text.ends_with(".anim.desc");
		}
		return value.is_object() && res::reference_from_json(value).has_value();
	}

	// Where a value of the file is, in the order of the file.
	struct place
	{
		std::string pointer;
		std::size_t order = 0;
	};

	// One prefab or world of the file (a level holds its worlds inside).
	struct unit_place
	{
		std::string pointer;
		const json::object* root = nullptr;
	};

	// What a file says that matters here.
	struct file_index
	{
		std::map<const json::value*, place> places;
		std::vector<unit_place> units;
		std::vector<const json::value*> references;
		// The controllers and the records of one.
		std::vector<const json::value*> controllers;
		std::vector<const json::value*> controller_records;
		// The records that change a clip of a collection by its place in the list of version 1.
		std::vector<const json::value*> clip_records;
		bool names_controller = false;

		void read(const json::value& value, const std::string& pointer, bool in_components, bool in_unit, int depth)
		{
			if (depth > k_max_depth) return;
			if (const json::array* list = value.if_array()) {
				if (is_number_list(*list)) return;
				for (std::size_t i = 0; i < list->size(); ++i) read((*list)[i], std::format("{}/{}", pointer, i), false, in_unit, depth + 1);
				return;
			}
			const json::object* object = value.if_object();
			if (!object) return;
			places.emplace(&value, place{ pointer, places.size() });
			const std::string_view type = text_in(*object, "__type");
			if (type == k_controller_type) names_controller = true;
			if (text_in(*object, "component") == k_controller_type) {
				names_controller = true;
				controller_records.push_back(&value);
			}
			if (text_in(*object, "component") == k_collection_type && changes_old_clips(*object)) clip_records.push_back(&value);
			if (!in_unit && !in_components && (type == "prefab_desc" || type == "world_desc")) {
				units.push_back({ pointer, object });
				in_unit = true;
			}
			for (const auto& member : *object) {
				const std::string at = pointer + "/" + token(member.key());
				if (in_components) {
					places.emplace(&member.value(), place{ at, places.size() });
					const json::object* component = member.value().if_object();
					const std::string_view own_type = component ? text_in(*component, "__type") : std::string_view{};
					if ((own_type.empty() ? std::string_view{ member.key() } : own_type) == k_controller_type) {
						names_controller = true;
						if (!member.value().is_null()) controllers.push_back(&member.value());
					}
				}
				if ((in_components || member.key() == "__parent" || member.key() == "value" || member.key() == "worlds") && may_refer(member.value())) {
					references.push_back(&member.value());
				}
				read(member.value(), at, member.key() == "components" && !in_components, in_unit, depth + 1);
			}
		}
	};

	std::string path_text(const node_path& path)
	{
		std::string out;
		for (const std::uint64_t id : path) out += "/" + desc::format_node_id(id);
		return out.empty() ? "the root" : out;
	}

	json::array target_json(std::span<const std::uint64_t> path)
	{
		json::array out;
		for (const std::uint64_t id : path) out.emplace_back(json::string(desc::format_node_id(id)));
		return out;
	}

	bool is_target(const json::object& record, std::span<const std::uint64_t> path)
	{
		const json::value* target = record.if_contains("target");
		if (!target) return path.empty();
		if (!target->is_array() || target->as_array().size() != path.size()) return false;
		return std::ranges::equal(target->as_array(), path, [](const json::value& id, std::uint64_t wanted) {
			return id.is_string() && desc::parse_node_id(std::string_view{ id.as_string() }) == wanted;
		});
	}

	json::object whole_player(const json::value& clip, const json::object& fields)
	{
		json::object out{ { "__type", json::string(k_player_type) }, { "__version", 1 } };
		if (!clip.is_null()) out["clip"] = clip;
		for (const std::string_view name : { "playing", "speed", "wrap" }) out[name] = fields.at(name);
		for (const std::string_view name : { "paused", "unscaled" }) {
			if (fields.at(name) == json::value(true)) out[name] = true;
		}
		return out;
	}

	// The fields a record or a component writes, with the names of a player. False with `problem`: its clip cannot play.
	bool translate(const json::object& written, const std::vector<clip_entry>& clips, json::object& out, std::string& problem)
	{
		for (const auto& member : written) {
			const std::string_view name = member.key();
			const json::value& value = member.value();
			if (name == "default_animation" && value.is_string()) {
				json::value clip = clip_named(clips, std::string_view{ value.as_string() }, problem);
				if (clip.is_null()) return false;
				out["clip"] = std::move(clip);
			} else if (name == "speed" && value.is_number()) {
				out["speed"] = value;
			} else if (name == "autoplay" && value.is_bool()) {
				out["playing"] = value;
			} else if (name == "loop" && value.is_bool()) {
				out["wrap"] = json::string(value.as_bool() ? "loop" : "once");
			} else if (name == "clip" || name == "playing" || name == "paused" || name == "unscaled" || name == "wrap") {
				out[name] = value;
			}
		}
		return true;
	}

	constexpr std::string_view k_plays_first = "The model plays its first clip in a loop now. ";

	std::string record_left(std::string_view pointer, std::string_view why, bool plays_first = false)
	{
		return std::format("the change of an animation controller at {} stays as it is and does nothing: {}. {}{}", pointer, why,
			plays_first ? k_plays_first : std::string_view{}, k_advice);
	}

	std::string clip_record_left(std::string_view pointer)
	{
		return std::format("the change of a clip at {} stays as it is and does nothing: choose the clip again in the Inspector", pointer);
	}

	// The key of a component whose key a JSON pointer escapes.
	std::string key_of(const json::object& components, const json::value& wanted)
	{
		const auto found = std::ranges::find_if(components, [&wanted](const auto& member) { return member.value() == wanted; });
		return found == components.end() ? std::string{} : std::string(found->key());
	}

	std::string_view player_key(std::string_view key)
	{
		return key == k_controller_type ? k_player_type : key;
	}

	bool step_ran(const scan_result& scan)
	{
		const std::vector<std::string>& ran = scan.manifest.applied_steps;
		return std::ranges::find(ran, "engine.anim_clips") != ran.end();
	}

	// Whether the step has been through the file, or the file came after it: what it does not say was never otherwise. Not before
	// the step ran in the project: the new editor may save a level of 0.3 before that, and its models did play. A world that is
	// still of 0.3 later (from another branch) shows it by its version; a prefab shows nothing.
	bool is_migrated(const scan_result& scan, const std::string& path, std::string_view unit)
	{
		// The step 5 -> 6 of world_desc came with the end of the controllers (#1474).
		constexpr int first_world_without_controllers = 6;
		if (!step_ran(scan)) return false;
		const scanned_file* file = scan.find(path);
		if (!file) return true;
		const auto object = std::ranges::find(file->objects, unit, &typed_object::pointer);
		return object == file->objects.end() || object->type != "world_desc" || object->version >= first_world_without_controllers;
	}

	// The clip an old record asks for, "" for none.
	std::string_view clip_asked(const json::object& record)
	{
		const json::value* value = record.if_contains("value");
		if (!value) return {};
		if (text_in(record, "path") == "/default_animation") return value->is_string() ? std::string_view{ value->as_string() } : std::string_view{};
		return value->is_object() ? text_in(value->as_object(), "default_animation") : std::string_view{};
	}
}

struct player_planner::unit_of_file
{
	const file_index& index;
	const unit_place& place;
	bool same = true;
	// A model of it waits for a type step.
	bool later = false;
};

player_planner::player_planner(const desc_finder& finder, planner_source source)
	: m_finder(finder), m_source(std::move(source)),
	  m_before(reading::before, [this](const json::value& reference) -> const prefab_file& { return open(reference).before; }, limits_of()),
	  m_after(reading::after, [this](const json::value& reference) -> const prefab_file& { return open(reference).after; }, limits_of())
{
}

limits player_planner::limits_of() const
{
	const prj::prefab_spawn_limits& set = m_source.scan.manifest.prefab_limits;
	return { set.nesting_depth, set.nodes_per_spawn, m_source.stop };
}

player_planner::entry& player_planner::open(const json::value& reference)
{
	std::string text = json::serialize(reference);
	if (const auto known = m_by_reference.find(text); known != m_by_reference.end()) return *known->second;
	entry* found = nullptr;
	try {
		found = &open_tag(m_finder.tag_of(reference));
	} catch (const std::exception& e) {
		auto& made = m_files[text];
		made = std::make_unique<entry>();
		made->before.name = text;
		made->before.problem = journal_path_text(e.what());
		made->after = made->before;
		found = made.get();
	}
	m_by_reference.emplace(std::move(text), found);
	return *found;
}

std::string player_planner::name_of(const std::string& path) const
{
	const auto& assets = m_finder.assets().assets();
	const auto found = assets.find(path);
	return found == assets.end() ? path : "res://" + found->second.res_path;
}

player_planner::entry& player_planner::open_tag(const res::tag& tag)
{
	std::string name = tag.string();
	if (const std::optional<std::string> path = m_finder.project_path(tag)) name = name_of(*path);
	auto& made = m_files[name];
	if (made) return *made;
	made = std::make_unique<entry>();
	entry& out = *made;
	out.before.name = name;
	if (!name.ends_with(".desc")) {
		out.before.problem = std::format("{} is a model that was not imported: import it and choose the clip there", journal_path_text(tag.view()));
	} else {
		try {
			if (const std::optional<std::string> path = m_finder.project_path(tag)) {
				out.path = *path;
				out.migrates = m_source.migrates(*path);
				out.before.waits_for_step = out.migrates && !m_source.types_done;
				out.read = std::make_shared<const json::value>(m_source.read(*path));
			} else {
				out.read = std::make_shared<const json::value>(m_finder.read(tag));
			}
			out.before.root = out.read->if_object();
		} catch (const std::exception& e) {
			out.before.problem = std::format("{} cannot be read: {}", journal_path_text(tag.view()), journal_path_text(e.what()));
		}
	}
	out.before.migrated = is_migrated(m_source.scan, out.path, {});
	if (!out.before.root && out.before.problem.empty()) out.before.problem = std::format("{} is no JSON object", journal_path_text(tag.view()));
	out.after = out.before;
	return out;
}

bool player_planner::is_same(const std::string& name) const
{
	const auto found = m_files.find(name);
	return found != m_files.end() && found->second->at == entry::state::done && found->second->same;
}

const players_plan& player_planner::plan(const std::string& path)
{
	const std::string name = name_of(path);
	auto& made = m_files[name];
	if (!made) {
		made = std::make_unique<entry>();
		made->before.name = name;
		made->path = path;
		made->migrates = m_source.migrates(path);
		made->before.waits_for_step = made->migrates && !m_source.types_done;
		try {
			made->read = std::make_shared<const json::value>(m_source.read(path));
			made->before.root = made->read->if_object();
		} catch (const std::exception& e) {
			made->before.problem = journal_path_text(e.what());
		}
		made->before.migrated = is_migrated(m_source.scan, path, {});
		made->after = made->before;
	}
	entry& file = *made;
	work_out(file);
	return file.plan;
}

void player_planner::work_out(entry& file)
{
	if (file.at != entry::state::fresh) return;
	file.at = entry::state::busy;
	if (!file.before.root) {
		file.at = entry::state::done;
		return;
	}
	file_index index;
	index.read(*file.read, {}, false, false, 0);
	file.of_controllers = index.names_controller;
	// The files it is made from come first: what they turn into is what this one stands on.
	for (const json::value* reference : index.references) {
		entry& below = open(*reference);
		work_out(below);
		file.of_controllers = file.of_controllers || below.of_controllers;
	}
	// Whatever the record reaches, a controller or not: nothing brings it back.
	for (const json::value* record : index.clip_records) {
		if (file.migrates) file.plan.left.push_back(clip_record_left(index.places.at(record).pointer));
	}
	if (!file.of_controllers) {
		file.same = true;
		file.at = entry::state::done;
		return;
	}
	if (file.migrates) {
		if (text_in(*file.before.root, "__type") == k_controller_type) {
			file.plan.left.push_back(std::format("this file is an animation controller, which no engine reads now. {}", k_advice));
		}
		file.edited = std::make_shared<json::value>(*file.read);
		file.after.root = file.edited->if_object();
	}
	file.same = true;
	const std::vector<std::string> said = file.plan.left;
	for (const unit_place& place : index.units) {
		unit_of_file unit{ index, place };
		try {
			work_out(file, unit);
		} catch (const too_many_nodes& e) {
			file.plan = {};
			file.plan.left = said;
			file.plan.left.push_back(std::format("its animation is not migrated: {}", e.what()));
			file.edited = nullptr;
			file.after.root = file.before.root;
			file.same = true;
			break;
		}
		file.same = file.same && unit.same;
		file.plan.later = file.plan.later || unit.later;
	}
	if (file.edited && *file.edited != *file.read) file.plan.changed = file.edited;
	m_after.forget(file.after.name);
	file.at = entry::state::done;
}

void player_planner::work_out(entry& file, unit_of_file& unit)
{
	const file_index& index = unit.index;
	// Models one of the two readings has and the other passed by.
	std::set<node_path> opened;
	const auto skip = [this, &opened](const std::string& name, const node_path& at) {
		if (!is_same(name)) return false;
		const auto below = opened.lower_bound(at);
		return below == opened.end() || below->size() < at.size() || !std::equal(at.begin(), at.end(), below->begin());
	};
	prefab_file as_before = file.before;
	as_before.migrated = is_migrated(m_source.scan, file.path, unit.place.pointer);
	const auto place_of = [&index](const json::value* source) -> const place* {
		const auto found = index.places.find(source);
		return found == index.places.end() ? nullptr : &found->second;
	};
	using models = std::map<node_path, played>;
	const auto look = [&](composer& with, reading how, const prefab_file& as, const json::object& root) {
		models out;
		with.visit(as, root, skip, [&out, how](const node_path& path, const node& now) {
			played one = played_by(now, how);
			if (one.any || !one.problem.empty()) out.emplace(path, std::move(one));
		});
		return out;
	};
	models before = look(m_before, reading::before, as_before, *unit.place.root);
	const std::vector<applied_record> records = m_before.records();
	const std::map<const json::value*, node_path> controllers = m_before.controllers();
	const std::map<const json::value*, bool> taken_away = m_before.taken_away();

	const auto waits = [](const std::string& problem) { return problem == k_older_format; };
	const auto unit_after = [&]() -> json::object& {
		return unit.place.pointer.empty() ? file.edited->as_object() : file.edited->at_pointer(unit.place.pointer).as_object();
	};
	const auto look_after = [&] {
		return look(m_after, reading::after, file.after, file.edited ? unit_after() : *unit.place.root);
	};
	const played none;
	const auto model_at = [&none](const models& all, const node_path& path) -> const played& {
		const auto found = all.find(path);
		return found == all.end() ? none : found->second;
	};

	// A component or a record that stays; what its model plays instead is known only once the file is worked out.
	struct left_one
	{
		const place* at = nullptr;
		node_path path;
		std::string why;
	};
	std::vector<left_one> left_components;
	std::vector<left_one> left_records;
	std::map<std::size_t, std::string> left;
	const auto leave = [&](const place& at, std::string text, const std::string& problem) {
		if (waits(problem)) unit.later = true;
		else left.emplace(at.order, std::move(text));
	};

	if (file.edited) {
		const auto in_unit = [&](const place& at) {
			return at.pointer.starts_with(unit.place.pointer) && (at.pointer.size() == unit.place.pointer.size() || at.pointer[unit.place.pointer.size()] == '/');
		};
		// Why nothing of the file is known, if so.
		const std::string& file_problem = model_at(before, {}).problem;
		// The components.
		for (const json::value* source : index.controllers) {
			const place* at = place_of(source);
			if (at && in_unit(*at) && !controllers.contains(source)) {
				if (waits(file_problem)) unit.later = true;
				else left_components.push_back({ at, {}, file_problem.empty() ? std::string{ "it is on no node the engine reads" } : file_problem });
			}
		}
		for (const auto& [source, path] : controllers) {
			const place* at = place_of(source);
			if (!at) continue;
			const json::object* object = source->if_object();
			const played& model = model_at(before, path);
			std::string why;
			json::object fields;
			if (!object || (text_in(*object, "__type").empty() && res::reference_from_json(*source))) why = "it is a reference to another file";
			else if (object->contains("__parent")) why = "it takes its fields from another file";
			else if (model.both) why = "the node has a timeline_player_desc already";
			else if (!model.problem.empty()) why = model.problem;
			else if (translate(*object, model.clips, fields, why) && !fields.contains("clip")) {
				json::value first = clip_named(model.clips, {}, why);
				if (!first.is_null()) fields["clip"] = std::move(first);
			}
			if (!why.empty()) {
				if (waits(why)) unit.later = true;
				else left_components.push_back({ at, path, std::move(why) });
				continue;
			}
			json::object player{ { "playing", true }, { "paused", false }, { "speed", 1.0 }, { "unscaled", false }, { "wrap", "loop" } };
			for (const auto& field : fields) player[field.key()] = field.value();
			const json::value clip = player.at("clip");
			json::object& components = file.edited->at_pointer(parent_of(at->pointer)).as_object();
			std::string held = at->pointer.substr(at->pointer.rfind('/') + 1);
			if (!components.contains(held)) held = key_of(components, *source);
			components.erase(held);
			components[player_key(held)] = whole_player(clip, player);
			file.plan.notes.push_back(std::format("the animation controller at {} is a timeline_player_desc now", at->pointer));
		}
		// The records. What takes a component away finds the player only where the controller became one.
		std::vector<std::string> removals;
		std::set<const json::value*> reached;
		for (const applied_record& one : records) reached.insert(one.source);
		for (const json::value* source : index.controller_records) {
			const place* at = place_of(source);
			if (!at || !in_unit(*at) || reached.contains(source)) continue;
			leave(*at, record_left(at->pointer, file_problem.empty() ? std::string_view{ "it reaches no node" } : file_problem), file_problem);
		}
		for (const applied_record& one : records) {
			const place* at = place_of(one.source);
			if (!at) continue;
			const json::object& record = one.source->as_object();
			const bool named_so = text_in(record, "component") == k_controller_type;
			if (one.result == record_result::old_clips) {
				// One that names the type is said for the whole file.
				if (text_in(record, "component") != k_collection_type) left.emplace(at->order, clip_record_left(at->pointer));
				continue;
			}
			if (one.result == record_result::no_component || one.result == record_result::no_node) {
				if (!named_so) continue;
				const std::string& problem = one.problem.empty() ? model_at(before, one.at).problem : one.problem;
				std::string no_clip;
				const std::string_view asked = clip_asked(record);
				const std::vector<clip_entry>& clips = model_at(before, one.at).clips;
				if (!asked.empty() && !clips.empty()) clip_named(clips, asked, no_clip);
				const std::string why = !problem.empty() ? problem : !no_clip.empty() ? no_clip : one.result == record_result::no_node ? "its node is not there"
					: "there is no animation controller on the node it is for, so it did nothing before either";
				leave(*at, record_left(at->pointer, why), problem);
				continue;
			}
			if (one.result == record_result::other) continue;
			if (!named_so && one.kind != component_kind::controller && !speaks_of_controller(record)) continue;
			const played& model = model_at(before, one.at);
			json::object& changed = file.edited->at_pointer(at->pointer).as_object();
			std::string why = model.both ? std::string{ "the node has a timeline_player_desc already" } : model.problem;
			json::object fields;
			const json::value* value = record.if_contains("value");
			const std::string_view path = text_in(record, "path");
			if (why.empty() && one.result != record_result::removed && value) {
				json::object said;
				if (!path.empty()) said[path.substr(1)] = *value;
				else if (value->is_object()) said = value->as_object();
				if (translate(said, model.clips, fields, why)) {
					if (said.contains("__type")) fields["__type"] = json::string(k_player_type);
					if (one.result == record_result::created) {
						json::object player{ { "playing", true }, { "paused", false }, { "speed", 1.0 }, { "unscaled", false }, { "wrap", "loop" } };
						if (!fields.contains("clip")) fields["clip"] = clip_named(model.clips, {}, why);
						for (const auto& field : fields) player[field.key()] = field.value();
						const json::value clip = player.at("clip");
						fields = whole_player(clip, player);
					} else if (fields.empty()) {
						why = "it changes no field a player has";
					}
				}
			}
			if (!why.empty()) {
				if (waits(why)) unit.later = true;
				else left_records.push_back({ at, one.at, std::move(why) });
				continue;
			}
			changed["component"] = json::string(player_key(text_in(record, "component")));
			if (one.result == record_result::removed) {
				if (named_so) removals.push_back(at->pointer);
				continue;
			}
			if (changed.contains("version")) changed["version"] = 1;
			if (path.empty()) {
				changed["value"] = std::move(fields);
			} else {
				changed["path"] = std::format("/{}", std::string_view{ fields.begin()->key() });
				changed["value"] = json::value(fields.begin()->value());
			}
		}
		// A variant that takes the controller of its base away takes the player away.
		std::vector<std::string> renamed;
		for (const auto& [source, had] : taken_away) {
			const place* at = place_of(source);
			if (!at || !had || !at->pointer.ends_with("/animation_controller_desc")) continue;
			json::object& components = file.edited->at_pointer(parent_of(at->pointer)).as_object();
			if (components.contains(k_player_type)) continue;
			components.erase(k_controller_type);
			components[k_player_type] = nullptr;
			renamed.push_back(std::string(parent_of(at->pointer)));
		}
		if (!renamed.empty() || !removals.empty()) {
			look_after();
			std::set<const json::value*> idle;
			for (const applied_record& one : m_after.records()) {
				if (one.result == record_result::no_component) idle.insert(one.source);
			}
			for (const std::string& pointer : removals) {
				json::value& record = file.edited->at_pointer(pointer);
				if (idle.contains(&record)) record.as_object()["component"] = json::string(k_controller_type);
			}
			for (const std::string& pointer : renamed) {
				json::object& components = file.edited->at_pointer(pointer).as_object();
				const auto done = m_after.taken_away().find(components.if_contains(k_player_type));
				if (done != m_after.taken_away().end() && done->second) continue;
				components.erase(k_player_type);
				components[k_controller_type] = nullptr;
			}
		}
	}

	models after = look_after();
	for (const auto& [path, now] : after) {
		if (!before.contains(path)) opened.insert(path);
	}
	for (const auto& [path, was] : before) {
		if (!after.contains(path)) opened.insert(path);
	}
	if (!opened.empty()) {
		before = look(m_before, reading::before, as_before, *unit.place.root);
		after = look_after();
	}
	// The models this file says something about in the words of a controller, and those it says something about as they are now.
	std::set<node_path> told;
	std::set<node_path> settled;
	for (const auto& [source, path] : controllers) {
		if (place_of(source)) told.insert(path);
	}
	for (const applied_record& one : records) {
		const bool did_nothing = one.result == record_result::other || one.result == record_result::no_component || one.result == record_result::no_node;
		if (did_nothing || !place_of(one.source)) continue;
		const json::object& record = one.source->as_object();
		const bool old = text_in(record, "component") == k_controller_type || speaks_of_controller(record);
		(old ? told : settled).insert(one.at);
	}
	const auto differs = [&](const node_path& path, const played& was) {
		return was.any && was.problem.empty() && !was.both && !model_at(after, path).same_as(was);
	};
	const bool is_world = text_in(*unit.place.root, "__type") == "world_desc";
	// A prefab says it with a component of the node, so what is put over the prefab still comes over it; a level with a record,
	// as the Inspector does. Where the component is not enough (a record of the base comes over it), the second turn adds one.
	for (int turn = 0; file.edited && turn < (is_world ? 1 : 2); ++turn) {
		std::set<std::string> thinned;
		bool fixed = false;
		for (const auto& [path, was] : before) {
			if (!differs(path, was) || (as_before.migrated && !told.contains(path))) continue;
			// The nodes of the path this file spells out.
			struct raw_node
			{
				std::string pointer;
				json::object* object = nullptr;
			};
			std::vector<raw_node> chain{ { unit.place.pointer, &unit_after() } };
			for (const std::uint64_t id : path) {
				json::value* children = chain.back().object->if_contains("children");
				if (!children || !children->is_array()) break;
				json::array& list = children->as_array();
				const auto child = std::ranges::find_if(list, [id](const json::value& one) {
					return one.is_object() && desc::parse_node_id(text_in(one.as_object(), "__id")) == id && !one.as_object().contains("__remove");
				});
				if (child == list.end()) break;
				chain.push_back({ std::format("{}/children/{}", chain.back().pointer, child - list.begin()), &child->as_object() });
			}
			const played& now = model_at(after, path);
			const std::string key = now.any && !now.key.empty() ? now.key : std::string(k_player_type);
			const auto rest = [&path](std::size_t at) { return std::span<const std::uint64_t>(path).subspan(at); };
			const auto is_ours = [&](const json::value& value, std::size_t at) {
				const json::object* record = value.if_object();
				if (!record || !is_target(*record, rest(at)) || text_in(*record, "op") == "remove") return false;
				const std::string_view component = text_in(*record, "component");
				return component == k_player_type || component == key || component == player_key(was.key);
			};
			const auto records_of = [](const raw_node& one) -> json::array* {
				json::value* list = one.object->if_contains("overrides");
				return list ? list->if_array() : nullptr;
			};
			std::optional<std::size_t> holder;
			for (std::size_t i = chain.size(); i-- > 0 && !holder;) {
				const json::array* list = records_of(chain[i]);
				if (list && std::ranges::any_of(*list, [&](const json::value& one) { return is_ours(one, i); })) holder = i;
			}
			const auto refers = [](const raw_node& one) {
				if (one.object->contains("__parent")) return true;
				const json::value* components = one.object->if_contains("components");
				return components && components->is_object() && std::ranges::any_of(components->as_object(), [](const auto& member) {
					return may_refer(member.value()) || (member.value().is_object() && member.value().as_object().contains("__parent"));
				});
			};
			for (std::size_t i = chain.size(); i-- > 0 && !holder;) {
				if (refers(chain[i])) holder = i;
			}
			json::object player = whole_player(was.clip, was.fields);
			const bool spelled_out = chain.size() == path.size() + 1;
			if (spelled_out && (!holder || (!is_world && turn == 0))) {
				json::object& node = *chain.back().object;
				if (json::array* list = holder ? records_of(chain[*holder]) : nullptr) {
					for (json::value& one : *list) {
						if (!is_ours(one, *holder)) continue;
						one = nullptr;
						thinned.insert(chain[*holder].pointer + "/overrides");
					}
				}
				if (!node.contains("components") || !node.at("components").is_object()) node["components"] = json::object{};
				node.at("components").as_object()[key] = std::move(player);
				fixed = true;
				file.plan.notes.push_back(std::format("the node at {} has a whole timeline_player_desc of its own now: its prefab gives it none with its values",
					chain.back().pointer.empty() ? "the root" : chain.back().pointer));
				continue;
			}
			const std::size_t at = holder.value_or(chain.size() - 1);
			json::object& node = *chain[at].object;
			if (!records_of(chain[at])) node["overrides"] = json::array{};
			json::array& list = node.at("overrides").as_array();
			json::object whole{ { "target", target_json(rest(at)) }, { "component", json::string(key) }, { "path", "" }, { "value", std::move(player) },
				{ "version", 1 } };
			std::string where = std::format("{}/overrides/{}", chain[at].pointer, list.size());
			bool placed = false;
			for (std::size_t i = 0; i < list.size(); ++i) {
				if (!is_ours(list[i], at)) continue;
				if (!placed) {
					where = std::format("{}/overrides/{}", chain[at].pointer, i);
					list[i] = std::move(whole);
					placed = true;
				} else {
					list[i] = nullptr;
					thinned.insert(chain[at].pointer + "/overrides");
				}
			}
			if (!placed) list.emplace_back(std::move(whole));
			fixed = true;
			file.plan.notes.push_back(std::format("the instance changed at {} has a whole timeline_player_desc of its own now: its prefab gives it none with its values", where));
		}
		for (auto list = thinned.rbegin(); list != thinned.rend(); ++list) {
			json::array& all = file.edited->at_pointer(*list).as_array();
			all.erase(std::remove_if(all.begin(), all.end(), [](const json::value& record) { return record.is_null(); }), all.end());
		}
		if (!fixed) break;
		after = look_after();
	}
	if (file.edited) {
		for (const left_one& one : left_records) {
			left.emplace(one.at->order, record_left(one.at->pointer, one.why, model_at(after, one.path).automatic));
		}
		for (const left_one& one : left_components) {
			std::string text = std::format("the animation controller at {} is not migrated: {}. ", one.at->pointer, one.why);
			if (model_at(after, one.path).automatic) text += k_plays_first;
			left.emplace(one.at->order, text + std::string(k_advice));
		}
		for (auto& [order, text] : left) file.plan.left.push_back(std::move(text));
	}
	// Said once a file: a level may hold thousands of one model.
	struct counted
	{
		std::size_t count = 0;
		std::string first;

		void add(const node_path& path)
		{
			if (count++ == 0) first = path_text(path);
		}
	};
	counted stood;
	counted later;
	for (const auto& [path, was] : before) {
		if (waits(was.problem)) unit.later = unit.later || file.migrates;
		const played& now = model_at(after, path);
		if (was.stood && now.automatic && (!file.edited || !told.contains(path))) {
			// A file of the project names its own controller.
			if (file.edited) stood.add(path);
			else unit.same = false;
		}
		if (!differs(path, was)) continue;
		unit.same = false;
		if (!file.edited) continue;
		if (as_before.migrated && !told.contains(path)) {
			if (!settled.contains(path)) later.add(path);
			continue;
		}
		file.plan.left.push_back(std::format("the model at {} played {} and plays {} now. {}", path_text(path), was.text(), now.text(), k_advice));
	}
	for (const auto& [path, now] : after) {
		if (before.contains(path) || !now.any || !now.problem.empty()) continue;
		unit.same = false;
		if (file.edited) file.plan.left.push_back(std::format("the model at {} played nothing and plays {} now", path_text(path), now.text()));
	}
	if (stood.count > 0) {
		file.plan.left.push_back(std::format("{} model(s) stood still, as their prefab names a clip that is not there, and play their first clip now; the first is at {}",
			stood.count, stood.first));
	}
	if (later.count > 0) {
		file.plan.left.push_back(std::format("{} model(s) play without the animation controller of their prefab, which no engine reads now; the first is at {}. {}",
			later.count, later.first, k_advice));
	}
}
