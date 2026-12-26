#include "pmg_anim_clips.h"
#include <snk/project_migration/pmg_apply.h>
#include <snk/common/fs_paths.h>
#include <snk/desc/desc_pretty_json.h>
#include <snk/model_codec/res_asset_id.h>
#include <snk/resource/res_asset_meta.h>
#include <snk/resource/res_asset_walk.h>
#include <snk/resource/res_free_name.h>
#include <snk/resource/res_json_body.h>
#include <snk/scene/scn_clip_timeline.h>
#include <boost/json.hpp>
#include <algorithm>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <format>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
	namespace json = boost::json;
	using namespace prj::migration;

	constexpr int k_max_depth = 128;
	constexpr std::string_view k_collection_type = "animation_collection_desc";
	constexpr std::string_view k_animated_node_type = "animated_node_desc";
	constexpr std::string_view k_clip_type = "animation_clip_desc";
	constexpr std::string_view k_controller_type = "animation_controller_desc";
	constexpr std::string_view k_player_type = "timeline_player_desc";
	constexpr std::string_view k_controller_advice = "Add a timeline_player_desc to the node and choose its clip in the Inspector";
	constexpr std::string_view k_clip_suffix = ".anim.desc";

	using node_targets = std::map<std::string, std::vector<std::string>, std::less<>>;

	// A clip that is still written inside a desc: where, and the .anim.desc it makes or why it makes none.
	struct inline_clip
	{
		std::string pointer;
		std::string name;
		std::string file_text;
		std::vector<std::string> skipped_nodes;
		std::string problem;
	};

	std::string_view text_in(const json::object& object, std::string_view key)
	{
		const json::value* value = object.if_contains(key);
		return value && value->is_string() ? std::string_view{ value->as_string() } : std::string_view{};
	}

	std::string escaped_token(std::string_view key)
	{
		std::string out;
		for (const char c : key) {
			if (c == '~') out += "~0";
			else if (c == '/') out += "~1";
			else out += c;
		}
		return out;
	}

	bool holds_component(const json::object& node, std::string_view type)
	{
		const json::value* components = node.if_contains("components");
		if (!components || !components->is_object()) return false;
		return std::ranges::any_of(components->as_object(), [type](const auto& member) {
			return member.value().is_object() && text_in(member.value().as_object(), "__type") == type;
		});
	}

	// The animated nodes below `node` by name, the first of a name in the order of the tree: what the model import gives a
	// channel of that name.
	void collect_targets(const json::object& node, const std::vector<std::string>& path, node_targets& out, int depth)
	{
		const json::value* children = node.if_contains("children");
		if (depth > k_max_depth || !children || !children->is_array()) return;
		for (const json::value& item : children->as_array()) {
			if (!item.is_object()) continue;
			const json::object& child = item.as_object();
			std::vector<std::string> child_path = path;
			child_path.emplace_back(text_in(child, "__id"));
			if (holds_component(child, k_animated_node_type)) out.emplace(std::string(text_in(child, "name")), child_path);
			collect_targets(child, child_path, out, depth + 1);
		}
	}

	// `children` of a prefab before version 2 is an object and its nodes have no ids until the type steps ran.
	bool has_no_ids_yet(const json::object& node)
	{
		const json::value* children = node.if_contains("children");
		return children && children->is_object();
	}

	inline_clip convert(std::string pointer, std::string_view name, const json::value& clip, const json::object* node)
	{
		inline_clip out{ std::move(pointer), std::string(name), {}, {}, {} };
		if (!clip.is_object()) {
			out.problem = "it refers to a clip file, which is not converted";
			return out;
		}
		if (!node) {
			out.problem = "it is not on a node of this file, so the nodes it moves are not known";
			return out;
		}
		if (has_no_ids_yet(*node)) return out;
		node_targets targets;
		collect_targets(*node, {}, targets, 0);
		const auto target_of = [&targets](std::string_view node_name) -> std::optional<std::vector<std::string>> {
			const auto found = targets.find(node_name);
			return found == targets.end() ? std::nullopt : std::optional{ found->second };
		};
		const std::vector<std::byte> bytes = scn::timeline_file_of_clip(clip.as_object(), target_of, res::max_json_bytes, out.problem, out.skipped_nodes);
		if (!out.problem.empty()) return out;
		const json::value* channels = clip.as_object().if_contains("channels");
		if (channels && channels->is_object() && !channels->as_object().empty() && out.skipped_nodes.size() == channels->as_object().size()) {
			out.problem = "none of the nodes it moves is in this file";
			return out;
		}
		out.file_text.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
		return out;
	}

	void collect_clips(const json::value& value, const std::string& pointer, const json::object* component_of, std::vector<inline_clip>& out, int depth);

	void collect_clips(const json::object& object, const std::string& pointer, const json::object* component_of, std::vector<inline_clip>& out, int depth)
	{
		if (text_in(object, "__type") == k_collection_type) {
			const json::value* clips = object.if_contains("clips");
			if (!clips || !clips->is_array()) return;
			for (std::size_t i = 0; i < clips->as_array().size(); ++i) {
				const json::value& item = clips->as_array()[i];
				const std::string at = std::format("{}/clips/{}", pointer, i);
				const json::object* entry = item.if_object();
				if (entry && entry->contains("timeline")) continue;
				const json::value* kept = entry ? entry->if_contains("inline") : nullptr;
				const json::value& clip = kept ? *kept : item;
				out.push_back(convert(at, entry ? text_in(*entry, "name") : std::string_view{}, clip, component_of));
			}
			return;
		}
		for (const auto& member : object) {
			const std::string at = pointer + "/" + escaped_token(member.key());
			if (member.key() == "components" && member.value().is_object()) {
				for (const auto& component : member.value().as_object()) {
					collect_clips(component.value(), at + "/" + escaped_token(component.key()), &object, out, depth + 1);
				}
			} else {
				collect_clips(member.value(), at, nullptr, out, depth + 1);
			}
		}
	}

	void collect_clips(const json::value& value, const std::string& pointer, const json::object* component_of, std::vector<inline_clip>& out, int depth)
	{
		if (depth > k_max_depth) return;
		if (const json::object* object = value.if_object()) {
			collect_clips(*object, pointer, component_of, out, depth);
		} else if (const json::array* array = value.if_array()) {
			if (!array->empty() && array->front().is_number()) return;
			for (std::size_t i = 0; i < array->size(); ++i) collect_clips((*array)[i], std::format("{}/{}", pointer, i), nullptr, out, depth + 1);
		}
	}

	// The override records that change a clip of a collection by its place in the old list.
	void collect_overrides(const json::value& value, const std::string& pointer, std::vector<std::string>& out, int depth)
	{
		if (depth > k_max_depth) return;
		if (const json::array* array = value.if_array()) {
			if (!array->empty() && array->front().is_number()) return;
			for (std::size_t i = 0; i < array->size(); ++i) collect_overrides((*array)[i], std::format("{}/{}", pointer, i), out, depth + 1);
			return;
		}
		const json::object* object = value.if_object();
		if (!object) return;
		if (text_in(*object, "component") == k_collection_type && object->contains("target") && text_in(*object, "path").starts_with("/clips")) {
			const json::value* version = object->if_contains("version");
			const bool of_v1 = !version || !version->is_number() || version->to_number<double>() < 2.0;
			if (of_v1) out.push_back(pointer);
			return;
		}
		for (const auto& member : *object) collect_overrides(member.value(), pointer + "/" + escaped_token(member.key()), out, depth + 1);
	}

	// A field of animation_controller_desc as timeline_player_desc has it; nullopt: none, or a value of another kind.
	std::optional<std::pair<std::string_view, json::value>> player_field(std::string_view name, const json::value& value)
	{
		if (name == "speed" && value.is_number()) return std::pair{ std::string_view{ "speed" }, value };
		if (name == "autoplay" && value.is_bool()) return std::pair{ std::string_view{ "playing" }, value };
		if (name == "loop" && value.is_bool()) return std::pair{ std::string_view{ "wrap" }, json::value(value.as_bool() ? "loop" : "once") };
		return std::nullopt;
	}

	// A controller of a node, and the entry of the collection beside it that its player starts with; or why there is none.
	struct controller_site
	{
		std::string components;
		std::string key;
		std::string node;
		std::string clip;
		std::string problem;
	};

	controller_site site_of(const json::object& node, const std::string& pointer, std::string_view key, const std::vector<inline_clip>& clips)
	{
		controller_site site{ pointer + "/components", std::string(key), std::string(text_in(node, "name")), {}, {} };
		const json::object& components = node.at("components").as_object();
		const json::array* list = nullptr;
		std::string list_pointer;
		for (const auto& member : components) {
			const json::object* component = member.value().if_object();
			if (!component) continue;
			if (text_in(*component, "__type") == k_player_type) {
				site.problem = "the node has a timeline_player_desc already";
				return site;
			}
			if (text_in(*component, "__type") == k_collection_type && component->contains("clips") && component->at("clips").is_array()) {
				list = &component->at("clips").as_array();
				list_pointer = std::format("{}/{}/clips", site.components, escaped_token(member.key()));
			}
		}
		if (!list || list->empty()) {
			site.problem = "there are no clips on its node";
			return site;
		}
		const std::string_view wanted = text_in(components.at(key).as_object(), "default_animation");
		for (std::size_t i = 0; i < list->size(); ++i) {
			const json::object* entry = (*list)[i].if_object();
			const std::string at = std::format("{}/{}", list_pointer, i);
			if (!wanted.empty() && (!entry || text_in(*entry, "name") != wanted)) continue;
			const bool moves = std::ranges::any_of(clips, [&at](const inline_clip& clip) { return clip.pointer == at && clip.problem.empty(); });
			if ((entry && entry->contains("timeline")) || moves) site.clip = at;
			else site.problem = std::format("its clip '{}' stays inside the file and does not play", journal_path_text(entry ? text_in(*entry, "name") : ""));
			return site;
		}
		site.problem = std::format("its clip '{}' is not in the collection", journal_path_text(wanted));
		return site;
	}

	void collect_controllers(const json::value& value, const std::string& pointer, const std::vector<inline_clip>& clips, std::vector<controller_site>& out,
		int depth)
	{
		if (depth > k_max_depth) return;
		if (const json::array* array = value.if_array()) {
			if (!array->empty() && array->front().is_number()) return;
			for (std::size_t i = 0; i < array->size(); ++i) collect_controllers((*array)[i], std::format("{}/{}", pointer, i), clips, out, depth + 1);
			return;
		}
		const json::object* object = value.if_object();
		if (!object) return;
		if (const json::value* components = object->if_contains("components"); components && components->is_object()) {
			for (const auto& component : components->as_object()) {
				if (component.value().is_object() && text_in(component.value().as_object(), "__type") == k_controller_type) {
					out.push_back(site_of(*object, pointer, component.key(), clips));
				}
			}
		}
		for (const auto& member : *object) {
			collect_controllers(member.value(), pointer + "/" + escaped_token(member.key()), clips, out, depth + 1);
		}
	}

	// The override record of an instance that changes a controller, as one that changes the player; nullopt: it chooses a
	// clip by name, adds a controller, or is of no form known here.
	std::optional<json::object> player_record(const json::object& record)
	{
		json::object out = record;
		out["component"] = json::string(k_player_type);
		const std::string_view path = text_in(record, "path");
		if (text_in(record, "op") == "remove") return path.empty() ? std::optional{ std::move(out) } : std::nullopt;
		const json::value* value = record.if_contains("value");
		if (!value) return std::nullopt;
		if (out.contains("version")) out["version"] = 1;
		if (!path.empty()) {
			const auto field = player_field(path.substr(1), *value);
			if (!field) return std::nullopt;
			out["path"] = std::format("/{}", field->first);
			out["value"] = field->second;
			return out;
		}
		const json::object* fields = value->if_object();
		if (!fields) return std::nullopt;
		json::object changed;
		for (const auto& member : *fields) {
			const auto field = player_field(member.key(), member.value());
			if (!field) return std::nullopt;
			changed[field->first] = field->second;
		}
		out["value"] = std::move(changed);
		return out;
	}

	struct controller_record
	{
		std::string pointer;
		std::optional<json::object> moved;
	};

	void collect_controller_records(const json::value& value, const std::string& pointer, std::vector<controller_record>& out, int depth)
	{
		if (depth > k_max_depth) return;
		if (const json::array* array = value.if_array()) {
			if (!array->empty() && array->front().is_number()) return;
			for (std::size_t i = 0; i < array->size(); ++i) collect_controller_records((*array)[i], std::format("{}/{}", pointer, i), out, depth + 1);
			return;
		}
		const json::object* object = value.if_object();
		if (!object) return;
		if (text_in(*object, "component") == k_controller_type && object->contains("target")) {
			out.push_back({ pointer, player_record(*object) });
			return;
		}
		for (const auto& member : *object) collect_controller_records(member.value(), pointer + "/" + escaped_token(member.key()), out, depth + 1);
	}

	std::string controller_left(const controller_site& site)
	{
		return std::format("the animation controller{} is not migrated, its clip, speed and loop are lost: {}. {}",
			site.node.empty() ? std::string{} : std::format(" of node '{}'", journal_path_text(site.node)), site.problem, k_controller_advice);
	}

	std::string record_left(const controller_record& record)
	{
		return std::format("the change of an animation controller at {} stays as it is and does nothing. {}", record.pointer, k_controller_advice);
	}

	std::string where(const std::string& path, const inline_clip& clip)
	{
		return clip.name.empty() ? std::format("{}: the clip at {}", path, clip.pointer) : std::format("{}: clip '{}'", path, journal_path_text(clip.name));
	}

	std::pair<std::string_view, std::string_view> split_folder(std::string_view path)
	{
		const std::size_t slash = path.rfind('/');
		if (slash == std::string_view::npos) return { {}, path };
		return { path.substr(0, slash + 1), path.substr(slash + 1) };
	}

	// The files the model import recorded for this desc in its .resource (settings.made), by name beside it.
	std::set<std::string, std::less<>> made_by_import(project_step_context& context, const indexed_asset& owner)
	{
		std::set<std::string, std::less<>> made;
		if (owner.meta_path.empty()) return made;
		try {
			const res::asset_meta_result meta = res::read_asset_meta(context.files.read(owner.meta_path));
			if (!meta) return made;
			const json::value* recorded = meta.meta->settings.if_contains("made");
			if (!recorded || !recorded->is_object()) return made;
			for (const auto& file : recorded->as_object()) made.emplace(file.key());
		} catch (const std::exception& e) {
			context.warn(std::format("{}: its import record cannot be read: {}", owner.path, journal_path_text(e.what())));
		}
		return made;
	}

	// Gives each clip of one desc its .anim.desc: the one the model import wrote, else a new one beside the desc.
	class clip_files
	{
	public:
		clip_files(project_step_context& context, const indexed_asset& owner)
			: m_context(context), m_layers(context.assets.res_layers()), m_folder(split_folder(owner.path).first),
			  m_res_folder(split_folder(owner.res_path).first), m_made(made_by_import(context, owner))
		{
		}

		// The reference to the file of `clip`; nullopt with `problem` when there can be none.
		std::optional<json::value> file_of(const inline_clip& clip, std::string_view owner_file, std::string& problem)
		{
			const std::string stem = scn::clip_timeline_stem(owner_file, clip.name);
			if (stem.empty()) {
				problem = "no file name of it fits beside this file";
				return std::nullopt;
			}
			std::optional<std::string> changed;
			for (int n = 1; n < k_max_numbered; ++n) {
				const std::string name = n == 1 ? std::format("{}{}", stem, k_clip_suffix) : std::format("{}_{}{}", stem, n, k_clip_suffix);
				if (!m_context.assets.assets().contains(m_folder + name)) break;
				if (m_taken.contains(name)) continue;
				if (m_context.files.read(m_folder + name) == clip.file_text) return refer(name, false);
				if (!changed && m_made.contains(name)) changed = name;
			}
			if (changed) return refer(*changed, true);
			return create(stem, clip, problem);
		}

		std::string last_note;

	private:
		static constexpr int k_max_numbered = 1000;

		json::value reference(const std::string& name, const std::optional<res::asset_id>& id) const
		{
			const std::string tag = std::format("res://{}{}", m_res_folder, name);
			if (!id) return json::value(tag);
			return json::object{ { "guid", res::to_text(*id) }, { "path", tag } };
		}

		json::value refer(const std::string& name, bool changed)
		{
			m_taken.insert(name);
			last_note = changed ? std::format("{}{}, which the import made and which is not the same as the clip any more: kept as it is", m_folder, name)
				: std::format("{}{}, which was there already", m_folder, name);
			return reference(name, m_context.assets.id_of(std::string_view{ m_folder + name }));
		}

		std::optional<json::value> create(const std::string& stem, const inline_clip& clip, std::string& problem)
		{
			const std::string_view folder = m_res_folder.empty() ? std::string_view{} : std::string_view{ m_res_folder }.substr(0, m_res_folder.size() - 1);
			const res::free_name_result found = res::free_name(m_layers, folder, stem, k_clip_suffix, "_", [this](std::string_view res_path) {
				return m_created.contains(res::asset_name_key(res_path, true));
			});
			if (!found.ok()) {
				problem = std::format("no file can be named beside this one: {}", journal_path_text(found.error));
				return std::nullopt;
			}
			res::asset_meta meta;
			meta.guid = res::generate_asset_id();
			m_context.files.create(m_folder + found.name, clip.file_text);
			m_context.files.create(m_folder + found.name + std::string{ res::asset_meta_suffix }, res::write_asset_meta(meta));
			m_created.insert(res::asset_name_key(m_res_folder + found.name, true));
			last_note = std::format("{}{}, created", m_folder, found.name);
			return reference(found.name, meta.guid);
		}

		project_step_context& m_context;
		std::vector<std::filesystem::path> m_layers;
		std::string m_folder;
		std::string m_res_folder;
		std::set<std::string, std::less<>> m_made;
		// Names beside the desc that a clip of it refers to, and the res:// paths made here (res::asset_name_key).
		std::set<std::string, std::less<>> m_taken;
		std::set<std::string> m_created;
	};

	// Makes players of the controllers and of the records that change them. The clips have moved by now.
	std::size_t move_controllers(project_step_context& context, const std::string& path, json::value& root)
	{
		std::vector<controller_site> sites;
		collect_controllers(root, {}, {}, sites, 0);
		std::vector<controller_record> records;
		collect_controller_records(root, {}, records, 0);
		std::size_t moved = 0;
		for (const controller_site& site : sites) {
			if (!site.problem.empty()) {
				context.warn(std::format("{}: {}", path, controller_left(site)));
				continue;
			}
			json::object& components = root.at_pointer(site.components).as_object();
			json::object player{ { "__type", json::string(k_player_type) }, { "__version", 1 }, { "clip", root.at_pointer(site.clip + "/timeline") },
				{ "playing", true }, { "speed", 1.0 }, { "wrap", "loop" } };
			for (const auto& member : components.at(site.key).as_object()) {
				if (auto field = player_field(member.key(), member.value())) player[field->first] = std::move(field->second);
			}
			components.erase(site.key);
			components[site.key == k_controller_type ? k_player_type : std::string_view{ site.key }] = std::move(player);
			context.warn(std::format("{}: the animation controller{} is a timeline_player_desc now", path,
				site.node.empty() ? std::string{} : std::format(" of node '{}'", journal_path_text(site.node))));
			++moved;
		}
		for (controller_record& record : records) {
			if (!record.moved) {
				context.warn(std::format("{}: {}", path, record_left(record)));
				continue;
			}
			root.at_pointer(record.pointer) = std::move(*record.moved);
			++moved;
		}
		return moved;
	}

	struct file_outcome
	{
		std::size_t moved = 0;
		std::size_t left = 0;
	};

	file_outcome move_clips(project_step_context& context, const std::string& path)
	{
		file_outcome done;
		json::parse_options options;
		options.max_depth = k_max_depth;
		std::string text = context.files.read(path);
		if (text.starts_with("\xEF\xBB\xBF")) text.erase(0, 3);
		json::value root = json::parse(text, {}, options);
		const auto owner = context.assets.assets().find(path);
		if (!root.is_object() || owner == context.assets.assets().end()) {
			context.warn(std::format("{}: not migrated: {}", path, root.is_object() ? "a higher content root covers it" : "no JSON object"));
			++done.left;
			return done;
		}
		std::vector<inline_clip> clips;
		collect_clips(root, {}, nullptr, clips, 0);
		clip_files files(context, owner->second);
		for (inline_clip& clip : clips) {
			std::optional<json::value> reference;
			if (clip.problem.empty()) reference = files.file_of(clip, split_folder(path).second, clip.problem);
			if (!reference) {
				context.warn(std::format("{}: not migrated, it will not play: {}. {}", where(path, clip), clip.problem, k_clip_advice));
				++done.left;
				continue;
			}
			root.at_pointer(clip.pointer) = json::object{ { "name", clip.name }, { "timeline", std::move(*reference) } };
			context.warn(std::format("{}: now in {}", where(path, clip), files.last_note));
			if (!clip.skipped_nodes.empty()) {
				context.warn(std::format("{}: {} node(s) it moves are not in this file and were left out, the first is '{}'", where(path, clip),
					clip.skipped_nodes.size(), journal_path_text(clip.skipped_nodes.front())));
			}
			++done.moved;
		}
		const std::size_t players = move_controllers(context, path, root);
		if (done.moved > 0 || players > 0) {
			const std::vector<std::byte> bytes = desc::pretty_json_bytes(root);
			context.files.write(path, std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
		}
		return done;
	}
}

bool prj::migration::retired_animation_type(std::string_view type)
{
	return type == k_clip_type || type == k_controller_type;
}

prj::migration::anim_clips_state prj::migration::anim_clips_of(const json::object& root)
{
	anim_clips_state state;
	std::vector<inline_clip> clips;
	collect_clips(root, {}, nullptr, clips, 0);
	const auto add_left = [&state](std::string text) { state.left += (state.left.empty() ? "" : "; ") + std::move(text); };
	for (const inline_clip& clip : clips) {
		if (clip.problem.empty()) state.convertible = true;
		else add_left(std::format("clip '{}' stays inside this file and will not play: {}. {}", journal_path_text(clip.name), clip.problem, k_clip_advice));
	}
	std::vector<controller_site> controllers;
	collect_controllers(root, {}, clips, controllers, 0);
	for (const controller_site& site : controllers) {
		if (site.problem.empty()) state.convertible = true;
		else add_left(controller_left(site));
	}
	std::vector<controller_record> changes;
	collect_controller_records(root, {}, changes, 0);
	for (const controller_record& change : changes) {
		if (change.moved) state.convertible = true;
		else add_left(record_left(change));
	}
	std::vector<std::string> overrides;
	for (const auto& member : root) collect_overrides(member.value(), "/" + escaped_token(member.key()), overrides, 1);
	for (const std::string& pointer : overrides) {
		add_left(std::format("the change of a clip at {} stays as it is and does nothing: choose the clip again in the Inspector", pointer));
	}
	return state;
}

bool prj::migration::anim_clips_needed(const scan_result& scan)
{
	return std::ranges::any_of(scan.files, &scanned_file::inline_clips);
}

void prj::migration::anim_clips_apply(project_step_context& context)
{
	file_outcome total;
	for (const scanned_file& file : context.scan.files) {
		if (!file.inline_clips) continue;
		const file_outcome done = move_clips(context, file.path);
		total.moved += done.moved;
		total.left += done.left;
	}
	context.warn(std::format("{} animation clips refer to a .anim.desc, {} not migrated", total.moved, total.left));
}
