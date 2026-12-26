#include "pmg_anim_clips.h"
#include "pmg_desc_finder.h"
#include <snk/project_migration/pmg_apply.h>
#include <snk/common/fs_paths.h>
#include <snk/desc/desc_node_id.h>
#include <snk/desc/desc_pretty_json.h>
#include <snk/model_codec/res_asset_id.h>
#include <snk/model_codec/res_reference.h>
#include <snk/resource/res_asset_meta.h>
#include <snk/resource/res_asset_walk.h>
#include <snk/resource/res_free_name.h>
#include <snk/resource/res_json_body.h>
#include <snk/scene/scn_clip_timeline.h>
#include <boost/json.hpp>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <format>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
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

	std::vector<std::string> target_of(const json::object& record)
	{
		std::vector<std::string> out;
		const json::value* target = record.if_contains("target");
		if (!target || !target->is_array()) return out;
		for (const json::value& id : target->as_array()) out.emplace_back(id.is_string() ? std::string_view{ id.as_string() } : std::string_view{});
		return out;
	}

	bool same_node(std::string_view a, std::string_view b)
	{
		const std::optional<std::uint64_t> first = desc::parse_node_id(a);
		return first && first == desc::parse_node_id(b);
	}

	// Finds a clip of a model by its name from where a node or an instance of the model stands: through the children, the
	// prefabs nodes instantiate and the __parent of a prefab, in the project's files and the read-only layers.
	class model_clips
	{
	public:
		explicit model_clips(const desc_finder& finder) : m_finder(finder) {}

		struct answer
		{
			// The reference to the .anim.desc.
			std::optional<json::value> timeline;
			// The clip is still inside a file of the project, and the step moves it.
			bool will_move = false;
			// Neither: why.
			std::string problem;

			bool found() const { return timeline || will_move; }
		};

		// `name` empty: the first clip. `target`: node ids from `holder` down, as an override record has them.
		answer clip_of(const json::object& holder, std::span<const std::string> target, std::string_view name)
		{
			m_unread.clear();
			m_without_ids = false;
			const std::optional<place> found = find(holder, target, k_collection_type, true, 0);
			answer out;
			if (!found) {
				// The ids come with the type steps, which run before this step: only the scan sees such a file.
				out.will_move = m_without_ids;
				if (!out.will_move) out.problem = m_unread.empty() ? std::string{ "there are no clips on its node" } : m_unread;
				return out;
			}
			const json::value* clips = found->component->if_contains("clips");
			for (const json::value& item : clips && clips->is_array() ? clips->as_array() : m_no_clips) {
				const json::object* entry = item.if_object();
				const std::string_view entry_name = entry ? text_in(*entry, "name") : std::string_view{};
				if (!name.empty() && entry_name != name) continue;
				if (const json::value* timeline = entry ? entry->if_contains("timeline") : nullptr) {
					out.timeline = *timeline;
					return out;
				}
				const json::value* kept = entry ? entry->if_contains("inline") : nullptr;
				out.will_move = found->in_project && convert({}, entry_name, kept ? *kept : item, found->node).problem.empty();
				if (!out.will_move) out.problem = std::format("its clip '{}' has no .anim.desc", journal_path_text(entry_name));
				return out;
			}
			out.problem = name.empty() ? std::string{ "its collection has no clips" }
				: std::format("its clip '{}' is not in the collection", journal_path_text(name));
			return out;
		}

		// The controller the node has (as clip_of finds it) when it cannot become a player: its prefab keeps it, so a record that
		// changes one field of a player would change nothing. Null: there is a player, one that moves, or neither.
		const json::object* controller_left_at(const json::object& holder, std::span<const std::string> target)
		{
			if (find(holder, target, k_player_type, true, 0)) return nullptr;
			const std::optional<place> found = find(holder, target, k_controller_type, true, 0);
			if (!found || clip_of(*found->node, {}, text_in(*found->component, "default_animation")).found()) return nullptr;
			return found->component;
		}

	private:
		struct place
		{
			const json::object* component = nullptr;
			const json::object* node = nullptr;
			bool in_project = false;
		};

		struct file
		{
			std::shared_ptr<const json::object> root;
			bool in_project = false;
		};

		const file& file_of(const json::value& reference)
		{
			static const file none{};
			std::string named = json::serialize(reference);
			try {
				const res::tag tag = m_finder.tag_of(reference);
				named = tag.string();
				if (const auto known = m_files.find(named); known != m_files.end()) return known->second;
				file read{ std::make_shared<const json::object>(m_finder.read(tag)), m_finder.in_project(tag) };
				return m_files.emplace(named, std::move(read)).first->second;
			} catch (const std::exception& e) {
				m_unread = std::format("{} cannot be read: {}", journal_path_text(named), journal_path_text(e.what()));
				return none;
			}
		}

		std::optional<place> in_file(const json::value& reference, std::span<const std::string> target, std::string_view type, int depth)
		{
			const file& from = file_of(reference);
			// A prefab that is inside itself: the engine ignores the reference too.
			if (!from.root || std::ranges::find(m_open, from.root.get()) != m_open.end()) return std::nullopt;
			m_open.push_back(from.root.get());
			std::optional<place> found = find(*from.root, target, type, from.in_project, depth + 1);
			m_open.pop_back();
			return found;
		}

		// The component of `type` on the node at `target` below `node`.
		std::optional<place> find(const json::object& node, std::span<const std::string> target, std::string_view type, bool in_project, int depth)
		{
			if (depth > k_max_depth) return std::nullopt;
			const json::value* components = node.if_contains("components");
			const json::object* list = components ? components->if_object() : nullptr;
			if (target.empty()) {
				if (text_in(node, "__type") == type) return place{ &node, &node, in_project };
				if (list) {
					for (const auto& member : *list) {
						const json::object* component = member.value().if_object();
						// A collection over a __parent without clips of its own has those of the parent.
						if (component && text_in(*component, "__type") == type && (type != k_collection_type || component->contains("clips"))) {
							return place{ component, &node, in_project };
						}
					}
				}
			} else if (const json::value* children = node.if_contains("children")) {
				if (children->is_object()) m_without_ids = true;
				if (const json::array* items = children->if_array()) {
					for (const json::value& item : *items) {
						if (!item.is_object() || !same_node(text_in(item.as_object(), "__id"), target.front())) continue;
						if (auto found = find(item.as_object(), target.subspan(1), type, in_project, depth + 1)) return found;
					}
				}
			}
			if (list) {
				for (const auto& member : *list) {
					const json::value* reference = referred(member.value());
					if (!reference) continue;
					if (auto found = in_file(*reference, target, type, depth)) return found;
				}
			}
			if (const json::value* parent = node.if_contains("__parent")) return in_file(*parent, target, type, depth);
			return std::nullopt;
		}

		// The desc a component is, or is made from: a reference alone, or the __parent of a typed one.
		static const json::value* referred(const json::value& component)
		{
			if (component.is_string()) return component.as_string().empty() ? nullptr : &component;
			const json::object* object = component.if_object();
			if (!object) return nullptr;
			if (const json::value* parent = object->if_contains("__parent")) return parent;
			return !object->contains("__type") && res::reference_from_json(component) ? &component : nullptr;
		}

		const desc_finder& m_finder;
		const json::array m_no_clips;
		std::map<std::string, file> m_files;
		// The files find() is in.
		std::vector<const json::object*> m_open;
		std::string m_unread;
		bool m_without_ids = false;
	};

	// A controller of a node, and the clip its player starts with.
	struct controller_site
	{
		std::string components;
		std::string key;
		std::string node;
		model_clips::answer clip;
	};

	controller_site site_of(const json::object& node, const std::string& pointer, std::string_view key, model_clips& models)
	{
		controller_site site{ pointer + "/components", std::string(key), std::string(text_in(node, "name")), {} };
		if (holds_component(node, k_player_type)) {
			site.clip.problem = "the node has a timeline_player_desc already";
			return site;
		}
		site.clip = models.clip_of(node, {}, text_in(node.at("components").as_object().at(key).as_object(), "default_animation"));
		return site;
	}

	void collect_controllers(const json::value& value, const std::string& pointer, model_clips& models, std::vector<controller_site>& out, int depth)
	{
		if (depth > k_max_depth) return;
		if (const json::array* array = value.if_array()) {
			if (!array->empty() && array->front().is_number()) return;
			for (std::size_t i = 0; i < array->size(); ++i) collect_controllers((*array)[i], std::format("{}/{}", pointer, i), models, out, depth + 1);
			return;
		}
		const json::object* object = value.if_object();
		if (!object) return;
		if (const json::value* components = object->if_contains("components"); components && components->is_object()) {
			for (const auto& component : components->as_object()) {
				if (component.value().is_object() && text_in(component.value().as_object(), "__type") == k_controller_type) {
					out.push_back(site_of(*object, pointer, component.key(), models));
				}
			}
		}
		for (const auto& member : *object) {
			collect_controllers(member.value(), pointer + "/" + escaped_token(member.key()), models, out, depth + 1);
		}
	}

	json::object player_of(const json::object& controller, json::value clip)
	{
		json::object player{ { "__type", json::string(k_player_type) }, { "__version", 1 }, { "clip", std::move(clip) }, { "playing", true },
			{ "speed", 1.0 }, { "wrap", "loop" } };
		for (const auto& member : controller) {
			if (auto field = player_field(member.key(), member.value())) player[field->first] = std::move(field->second);
		}
		return player;
	}

	// An override record that changes a controller, as one that changes the player.
	struct controller_record
	{
		std::string pointer;
		std::optional<json::object> moved;
		// It chooses a clip that the step still moves: `moved` comes with the second pass.
		bool will_move = false;
		// Another record of the instance took it in.
		bool dropped = false;
		// Said in the report though it moved.
		std::string note;
		std::string problem;
	};

	// `holder`: the node that has the record, an instance or the root of a prefab over its __parent.
	controller_record player_record(const json::object& record, const json::object& holder, std::string pointer, model_clips& models)
	{
		controller_record out;
		out.pointer = std::move(pointer);
		json::object made = record;
		made["component"] = json::string(k_player_type);
		const std::string_view path = text_in(record, "path");
		const json::value* value = record.if_contains("value");
		if (text_in(record, "op") == "remove") {
			if (path.empty()) out.moved = std::move(made);
			else out.problem = "it removes one field";
			return out;
		}
		if (!value) {
			out.problem = "it has no value";
			return out;
		}
		if (made.contains("version")) made["version"] = 1;
		const auto clip_named = [&](std::string_view name) {
			const std::vector<std::string> target = target_of(record);
			return models.clip_of(holder, target, name);
		};
		const auto finish = [&](const model_clips::answer& clip) {
			out.will_move = !clip.timeline && clip.will_move;
			out.problem = clip.problem;
			if (clip.timeline) out.moved = std::move(made);
		};
		if (path == "/default_animation" && value->is_string()) {
			const model_clips::answer clip = clip_named(std::string_view{ value->as_string() });
			made["path"] = "/clip";
			if (clip.timeline) made["value"] = *clip.timeline;
			finish(clip);
			return out;
		}
		if (!path.empty()) {
			const auto field = player_field(path.substr(1), *value);
			if (!field) {
				out.problem = "it changes no field a player has";
				return out;
			}
			made["path"] = std::format("/{}", field->first);
			made["value"] = field->second;
			out.moved = std::move(made);
			return out;
		}
		const json::object* fields = value->if_object();
		if (!fields) {
			out.problem = "its value is no component";
			return out;
		}
		// With a __type it puts a whole controller on the node; without one it changes some fields of the controller there.
		const bool whole = fields->contains("__type");
		if (whole || fields->contains("default_animation")) {
			const model_clips::answer clip = clip_named(text_in(*fields, "default_animation"));
			if (clip.timeline) {
				json::object player = player_of(*fields, *clip.timeline);
				if (!whole) {
					for (const std::string_view key : { "__type", "__version" }) player.erase(key);
					if (!fields->contains("speed")) player.erase("speed");
					if (!fields->contains("autoplay")) player.erase("playing");
					if (!fields->contains("loop")) player.erase("wrap");
				}
				made["value"] = std::move(player);
			}
			finish(clip);
			return out;
		}
		json::object changed;
		for (const auto& member : *fields) {
			if (auto field = player_field(member.key(), member.value())) changed[field->first] = std::move(field->second);
		}
		made["value"] = std::move(changed);
		out.moved = std::move(made);
		return out;
	}

	// The records of one node whose controller stays in its prefab, as one that gives the node a whole player: the values of
	// that controller with what the records change. `out`: the same records, as player_record left them.
	void make_whole_player(const json::object& controller, const json::object& holder, const std::vector<const json::object*>& records,
		std::span<controller_record> out, model_clips& models)
	{
		json::object fields = controller;
		for (const json::object* record : records) {
			const json::value* value = record->if_contains("value");
			const std::string_view path = text_in(*record, "path");
			if (text_in(*record, "op") == "remove" || !value) return;
			if (!path.empty()) {
				fields[path.substr(1)] = *value;
			} else if (const json::object* changed = value->if_object()) {
				if (changed->contains("__type")) fields.clear();
				for (const auto& member : *changed) fields[member.key()] = member.value();
			}
		}
		const model_clips::answer clip = models.clip_of(holder, target_of(*records.front()), text_in(fields, "default_animation"));
		for (controller_record& record : out) {
			record.moved.reset();
			record.will_move = !clip.timeline && clip.will_move;
			record.problem = clip.found() ? std::string{} : "the controller of its prefab is not migrated, and " + clip.problem;
			record.dropped = clip.timeline && &record != &out.front();
		}
		if (!clip.timeline) return;
		json::object made = *records.front();
		made["component"] = json::string(k_player_type);
		made["path"] = "";
		made["value"] = player_of(fields, *clip.timeline);
		made["version"] = 1;
		out.front().moved = std::move(made);
		out.front().note = "has a whole timeline_player_desc of its own now: the animation controller of its prefab is not migrated";
	}

	void collect_node_records(const json::object& holder, const json::array& records, const std::string& at, model_clips& models,
		std::vector<controller_record>& out)
	{
		std::map<std::vector<std::string>, std::vector<std::size_t>> by_node;
		for (std::size_t i = 0; i < records.size(); ++i) {
			const json::object* record = records[i].if_object();
			if (record && text_in(*record, "component") == k_controller_type) by_node[target_of(*record)].push_back(i);
		}
		for (const auto& [target, indices] : by_node) {
			std::vector<const json::object*> of_node;
			std::vector<controller_record> made;
			for (const std::size_t i : indices) {
				of_node.push_back(&records[i].as_object());
				made.push_back(player_record(*of_node.back(), holder, std::format("{}/{}", at, i), models));
			}
			if (const json::object* controller = models.controller_left_at(holder, target)) {
				make_whole_player(*controller, holder, of_node, made, models);
			}
			std::ranges::move(made, std::back_inserter(out));
		}
	}

	void collect_controller_records(const json::value& value, const std::string& pointer, model_clips& models, std::vector<controller_record>& out, int depth)
	{
		if (depth > k_max_depth) return;
		if (const json::array* array = value.if_array()) {
			if (!array->empty() && array->front().is_number()) return;
			for (std::size_t i = 0; i < array->size(); ++i) {
				collect_controller_records((*array)[i], std::format("{}/{}", pointer, i), models, out, depth + 1);
			}
			return;
		}
		const json::object* object = value.if_object();
		if (!object) return;
		for (const auto& member : *object) {
			const std::string at = pointer + "/" + escaped_token(member.key());
			if (member.key() == "overrides" && member.value().is_array()) {
				collect_node_records(*object, member.value().as_array(), at, models, out);
			}
			collect_controller_records(member.value(), at, models, out, depth + 1);
		}
	}

	std::string controller_left(const controller_site& site)
	{
		return std::format("the animation controller{} is not migrated, its clip, speed and loop are lost: {}. {}",
			site.node.empty() ? std::string{} : std::format(" of node '{}'", journal_path_text(site.node)), site.clip.problem, k_controller_advice);
	}

	std::string record_left(const controller_record& record)
	{
		return std::format("the change of an animation controller at {} stays as it is and does nothing: {}. {}", record.pointer, record.problem,
			k_controller_advice);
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

	json::value parsed(project_step_context& context, const std::string& path)
	{
		return parse_desc_text(context.files.read(path), path);
	}

	void save(project_step_context& context, const std::string& path, const json::value& root)
	{
		const std::vector<std::byte> bytes = desc::pretty_json_bytes(root);
		context.files.write(path, std::string_view(reinterpret_cast<const char*>(bytes.data()), bytes.size()));
	}

	// Makes players of the controllers and of the records that change them, after the clips of every file have moved: an
	// instance names a clip of another file.
	void move_controllers(project_step_context& context, const std::string& path, model_clips& models)
	{
		json::value root = parsed(context, path);
		std::vector<controller_site> sites;
		collect_controllers(root, {}, models, sites, 0);
		std::vector<controller_record> records;
		collect_controller_records(root, {}, models, records, 0);
		bool changed = false;
		// The records first: their pointers do not go through the components that change below.
		std::set<std::string> thinned;
		for (controller_record& record : records) {
			if (record.dropped) {
				root.at_pointer(record.pointer) = nullptr;
				thinned.insert(record.pointer.substr(0, record.pointer.rfind('/')));
				continue;
			}
			if (!record.note.empty()) context.warn(std::format("{}: the instance changed at {} {}", path, record.pointer, record.note));
			if (!record.moved) {
				context.warn(std::format("{}: {}", path, record_left(record)));
				continue;
			}
			root.at_pointer(record.pointer) = std::move(*record.moved);
			changed = true;
		}
		for (const controller_site& site : sites) {
			if (!site.clip.timeline) {
				context.warn(std::format("{}: {}", path, controller_left(site)));
				continue;
			}
			json::object& components = root.at_pointer(site.components).as_object();
			json::object player = player_of(components.at(site.key).as_object(), *site.clip.timeline);
			components.erase(site.key);
			components[site.key == k_controller_type ? k_player_type : std::string_view{ site.key }] = std::move(player);
			context.warn(std::format("{}: the animation controller{} is a timeline_player_desc now", path,
				site.node.empty() ? std::string{} : std::format(" of node '{}'", journal_path_text(site.node))));
			changed = true;
		}
		// Last, as it moves what the pointers above name.
		for (const std::string& list : thinned) {
			json::array& all = root.at_pointer(list).as_array();
			all.erase(std::remove_if(all.begin(), all.end(), [](const json::value& record) { return record.is_null(); }), all.end());
		}
		if (changed) save(context, path, root);
	}

	struct file_outcome
	{
		std::size_t moved = 0;
		std::size_t left = 0;
	};

	file_outcome move_clips(project_step_context& context, const std::string& path)
	{
		file_outcome done;
		json::value root = parsed(context, path);
		const auto owner = context.assets.assets().find(path);
		if (owner == context.assets.assets().end()) {
			context.warn(std::format("{}: not migrated: a higher content root covers it", path));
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
		if (done.moved > 0) save(context, path, root);
		return done;
	}
}

bool prj::migration::retired_animation_type(std::string_view type)
{
	return type == k_clip_type || type == k_controller_type;
}

prj::migration::anim_clips_state prj::migration::anim_clips_of(const json::object& root, const desc_finder& finder)
{
	anim_clips_state state;
	std::vector<inline_clip> clips;
	collect_clips(root, {}, nullptr, clips, 0);
	const auto add_left = [&state](std::string text) { state.left += (state.left.empty() ? "" : "; ") + std::move(text); };
	for (const inline_clip& clip : clips) {
		if (clip.problem.empty()) state.convertible = true;
		else add_left(std::format("clip '{}' stays inside this file and will not play: {}. {}", journal_path_text(clip.name), clip.problem, k_clip_advice));
	}
	model_clips models(finder);
	const json::value whole(root);
	std::vector<controller_site> controllers;
	collect_controllers(whole, {}, models, controllers, 0);
	for (const controller_site& site : controllers) {
		if (site.clip.found()) state.convertible = true;
		else add_left(controller_left(site));
	}
	std::vector<controller_record> changes;
	collect_controller_records(whole, {}, models, changes, 0);
	for (const controller_record& change : changes) {
		if (change.moved || change.will_move || change.dropped) state.convertible = true;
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
	const desc_finder finder(context.assets, [&context](const std::string& path) { return context.files.read(path); });
	model_clips models(finder);
	for (const scanned_file& file : context.scan.files) {
		if (file.inline_clips && context.assets.assets().contains(file.path)) move_controllers(context, file.path, models);
	}
	context.warn(std::format("{} animation clips refer to a .anim.desc, {} not migrated", total.moved, total.left));
}
