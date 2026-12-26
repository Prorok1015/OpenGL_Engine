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

	// As the engine reads it: the __type of a component, else its key.
	std::string_view component_type(std::string_view key, const json::value& component)
	{
		const json::object* object = component.if_object();
		if (!object) return {};
		const std::string_view type = text_in(*object, "__type");
		return type.empty() ? key : type;
	}

	bool holds_component(const json::object& node, std::string_view type)
	{
		const json::value* components = node.if_contains("components");
		if (!components || !components->is_object()) return false;
		return std::ranges::any_of(components->as_object(), [type](const auto& member) {
			return component_type(member.key(), member.value()) == type;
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

	inline_clip convert(std::string pointer, std::string_view name, const json::value& clip, const json::object* node, std::string_view owner_file)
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
		if (scn::clip_timeline_stem(owner_file, name).empty()) {
			out.problem = "no file name of it fits beside this file";
			return out;
		}
		if (has_no_ids_yet(*node)) return out;
		node_targets targets;
		collect_targets(*node, {}, targets, 0);
		if (holds_component(*node, k_animated_node_type)) {
			// The root of a model has no name in its file: the one channel no other node takes is the root's.
			if (const json::value* channels = clip.as_object().if_contains("channels"); channels && channels->is_object()) {
				std::vector<std::string> unnamed;
				for (const auto& channel : channels->as_object()) {
					if (!targets.contains(std::string_view{ channel.key() })) unnamed.emplace_back(channel.key());
				}
				if (unnamed.size() == 1) targets.emplace(unnamed.front(), std::vector<std::string>{});
			}
		}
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

	void collect_clips(const json::value& value, const std::string& pointer, const json::object* component_of,
		std::string_view owner_file, std::vector<inline_clip>& out, int depth);

	void collect_clips(const json::object& object, const std::string& pointer, const json::object* component_of, std::string_view owner_file,
		std::vector<inline_clip>& out, int depth)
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
				out.push_back(convert(at, entry ? text_in(*entry, "name") : std::string_view{}, clip, component_of, owner_file));
			}
			return;
		}
		for (const auto& member : object) {
			const std::string at = pointer + "/" + escaped_token(member.key());
			if (member.key() == "components" && member.value().is_object()) {
				for (const auto& component : member.value().as_object()) {
					collect_clips(component.value(), at + "/" + escaped_token(component.key()), &object, owner_file, out, depth + 1);
				}
			} else {
				collect_clips(member.value(), at, nullptr, owner_file, out, depth + 1);
			}
		}
	}

	void collect_clips(const json::value& value, const std::string& pointer, const json::object* component_of, std::string_view owner_file,
		std::vector<inline_clip>& out, int depth)
	{
		if (depth > k_max_depth) return;
		if (const json::object* object = value.if_object()) {
			collect_clips(*object, pointer, component_of, owner_file, out, depth);
		} else if (const json::array* array = value.if_array()) {
			if (!array->empty() && array->front().is_number()) return;
			for (std::size_t i = 0; i < array->size(); ++i) collect_clips((*array)[i], std::format("{}/{}", pointer, i), nullptr, owner_file, out, depth + 1);
		}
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

	std::string_view name_of(std::string_view path)
	{
		return path.substr(path.rfind('/') + 1);
	}

	// Where a node stands: `path` are the ids from `root` down to it. A node of a variant (a prefab over a __parent) says only
	// what it changes, the rest is found from the root.
	struct node_spot
	{
		const json::object* root = nullptr;
		std::vector<std::string> path;
		// How many ids of the path lead to the node whose override records are asked about.
		std::size_t holder = 0;

		node_spot at(std::span<const std::string> target) const
		{
			node_spot out = *this;
			out.holder = path.size();
			out.path.insert(out.path.end(), target.begin(), target.end());
			return out;
		}
	};

	// Words only the controller has: a record with one was written for it, also when the prefab has its player already.
	bool of_controller(const json::object& record)
	{
		const auto old = [](std::string_view field) { return field == "default_animation" || field == "autoplay" || field == "loop"; };
		const std::string_view path = text_in(record, "path");
		if (!path.empty()) return old(path.substr(1));
		const json::value* value = record.if_contains("value");
		const json::object* fields = value ? value->if_object() : nullptr;
		return fields && (text_in(*fields, "__type") == k_controller_type
			|| std::ranges::any_of(*fields, [&old](const auto& member) { return old(member.key()); }));
	}

	std::string_view player_key(std::string_view key)
	{
		return key == k_controller_type ? k_player_type : key;
	}

	// What a node of a model has, from where it or an instance of the model stands: through the children, the prefabs nodes
	// instantiate and the __parent of a prefab, in the project's files and the read-only layers.
	class model_clips
	{
	public:
		// `migrates`: whether the step works on this file of the project.
		using file_filter = std::function<bool(const std::string& path)>;

		// `clips_moved`: the clips have had their turn, one that is still inside a file stays there.
		model_clips(const desc_finder& finder, file_filter migrates, bool clips_moved)
			: m_finder(finder), m_migrates(std::move(migrates)), m_clips_moved(clips_moved)
		{
		}

		// The file whose nodes are asked about; it is not read again.
		void enter(const json::object& root, const std::string& path) { m_here = file{ {}, &root, path, true }; }

		struct answer
		{
			// The reference to the .anim.desc.
			std::optional<json::value> timeline;
			// The clip is still inside a file of the project, and the step moves it.
			bool will_move = false;
			// Neither: why.
			std::string problem;

			bool found() const { return timeline || will_move; }
			std::string why() const { return problem.empty() ? std::string{ "its clip could not be moved to a file" } : problem; }
		};

		// `name` empty: the first clip.
		answer clip_of(const node_spot& spot, std::string_view name)
		{
			m_unread.clear();
			m_without_ids = false;
			const std::optional<place> found = find(*spot.root, spot.path, wanted{ k_collection_type, {} }, m_here, 0);
			answer out;
			if (!found || !found->component) {
				// The ids come with the type steps, which run before this step: only the scan sees such a file.
				out.will_move = !found && m_without_ids && !m_clips_moved;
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
				out.will_move = !m_clips_moved && found->from->migrates
					&& convert({}, entry_name, kept ? *kept : item, found->node, name_of(found->from->path)).problem.empty();
				if (!out.will_move) out.problem = std::format("its clip '{}' has no .anim.desc", journal_path_text(entry_name));
				return out;
			}
			out.problem = name.empty() ? std::string{ "its collection has no clips" }
				: std::format("its clip '{}' is not in the collection", journal_path_text(name));
			return out;
		}

		// The player a node ends up with, as the engine composes it: the component of the innermost prefab that has one, then the
		// records of every prefab around it, an outer one after an inner one.
		struct composed
		{
			// There is a controller or a player.
			bool exists = false;
			// Once the project is migrated the node has a player with just these values, under `key`.
			bool lives = false;
			// Under the key is a component of another type.
			bool other = false;
			std::string_view key = k_player_type;
			// As timeline_player_desc has them, without the clip.
			json::object fields;
			answer clip;
			// Why the values are not known, or why there is none.
			std::string problem;
		};

		// What is under `key` of the node before the records at `spot.holder` change it. The records name a component by its
		// key, which need not be its type.
		composed composed_at(const node_spot& spot, std::string_view key)
		{
			composed out = innermost(spot, key);
			if (out.other) return out;
			std::vector<layer> layers;
			collect_layers(*spot.root, spot.path, key, m_here, 0, spot, true, layers);
			for (const layer& one : layers) put_on(out, one, spot);
			return out;
		}

		// One record over the player so far.
		void merge(composed& into, const json::object& record, const node_spot& spot)
		{
			const std::string_view path = text_in(record, "path");
			const json::value* value = record.if_contains("value");
			if (text_in(record, "op") == "remove") {
				if (path.empty()) into = composed{};
				return;
			}
			if (!value || (path.empty() && !value->is_object())) return;
			if (!into.exists) {
				if (!path.empty()) return;
				begin(into, text_in(record, "component") == k_player_type);
				if (text_in(record, "component") != k_player_type) into.clip = clip_of(spot, {});
			}
			if (!path.empty()) {
				set_field(into, path.substr(1), *value, spot);
				return;
			}
			for (const auto& member : value->as_object()) set_field(into, member.key(), member.value(), spot);
		}

		// Whether the prefab under the variant `spot` is in has or gets a player where it had the controller `key`.
		bool base_has_player(const node_spot& spot, std::string_view key)
		{
			const json::value* parent = spot.root->if_contains("__parent");
			if (!parent) return false;
			const std::optional<place> player = in_file(*parent, spot.path, wanted{ {}, player_key(key) }, 0);
			if (player && player->component && component_type(player_key(key), *player->value) == k_player_type) return true;
			const std::optional<place> found = in_file(*parent, spot.path, wanted{ {}, key }, 0);
			return found && found->component && component_type(key, *found->value) == k_controller_type
				&& becomes_player(*found, clip_of(spot, text_in(*found->component, "default_animation")));
		}

		bool is_collection(const node_spot& spot, std::string_view key)
		{
			if (key == k_collection_type) return true;
			const std::optional<place> found = find(*spot.root, spot.path, wanted{ {}, key }, m_here, 0);
			return found && found->component && component_type(key, *found->value) == k_collection_type;
		}

	private:
		struct file
		{
			std::shared_ptr<const json::object> held;
			const json::object* root = nullptr;
			std::string path;
			bool migrates = false;
		};

		// By its key when there is one, else by its type.
		struct wanted
		{
			std::string_view type;
			std::string_view key;
		};

		struct place
		{
			// Null: a variant takes the component away, or it is no object.
			const json::object* component = nullptr;
			const json::value* value = nullptr;
			const json::object* node = nullptr;
			const file* from = nullptr;
		};

		// The records of one prefab around the node that change the component.
		struct layer
		{
			const file* from = nullptr;
			std::vector<const json::object*> records;
		};

		static bool becomes_player(const place& controller, const answer& clip)
		{
			return controller.from->migrates && !controller.component->contains("__parent")
				&& !holds_component(*controller.node, k_player_type) && clip.found();
		}

		static void begin(composed& into, bool as_player)
		{
			into = composed{};
			into.exists = true;
			into.fields = json::object{ { "playing", true }, { "speed", 1.0 }, { "wrap", json::string(as_player ? "as_clip" : "loop") } };
		}

		void set_field(composed& into, std::string_view name, const json::value& value, const node_spot& spot)
		{
			if (name == "default_animation" && value.is_string()) {
				into.clip = clip_of(spot, std::string_view{ value.as_string() });
			} else if (name == "clip") {
				into.clip = answer{ value, false, {} };
			} else if (name == "playing" || name == "paused" || name == "unscaled" || name == "wrap") {
				into.fields[name] = value;
			} else if (auto field = player_field(name, value)) {
				into.fields[field->first] = std::move(field->second);
			}
		}

		composed innermost(const node_spot& spot, std::string_view key)
		{
			composed out;
			m_unread.clear();
			const auto look = [&](std::string_view at) { return find(*spot.root, spot.path, wanted{ {}, at }, m_here, 0); };
			std::optional<place> found = look(player_key(key));
			const bool is_player = found && found->component && component_type(player_key(key), *found->value) == k_player_type;
			if (!is_player) found = look(key);
			if (!found || !found->value || found->value->is_null()) {
				if (!found) out.problem = m_unread;
				return out;
			}
			if (!is_player && component_type(key, *found->value) != k_controller_type) {
				out.other = true;
				return out;
			}
			begin(out, is_player);
			out.key = player_key(key);
			if (!is_player) out.clip = clip_of(spot, text_in(*found->component, "default_animation"));
			for (const auto& member : *found->component) {
				if (member.key() != "default_animation") set_field(out, member.key(), member.value(), spot);
			}
			if (found->component->contains("__parent")) out.problem = "the one of its prefab takes its fields from another file";
			out.lives = is_player || becomes_player(*found, out.clip);
			return out;
		}

		// What the records of one prefab leave, as the step treats them: they change a player in place, or make a whole one.
		void put_on(composed& into, const layer& one, const node_spot& spot)
		{
			const bool lived = into.lives;
			bool unchanged_by_step = true;
			for (const json::object* record : one.records) {
				const bool old = text_in(*record, "component") != k_player_type && of_controller(*record);
				if (old || text_in(*record, "component") == k_controller_type) unchanged_by_step = false;
				if (lived && old) {
					composed tried = into;
					merge(tried, *record, spot);
					// A record of a clip that is not there stays as it is and does nothing.
					if (tried.exists && !tried.clip.found() && into.clip.found()) continue;
				}
				merge(into, *record, spot);
			}
			if (!into.exists) {
				into.lives = false;
				return;
			}
			const bool step_does_it = unchanged_by_step || one.from->migrates;
			if (lived) {
				into.lives = step_does_it;
				return;
			}
			into.lives = step_does_it && into.problem.empty() && into.clip.found();
			if (into.lives) into.key = k_player_type;
		}

		void collect_layers(const json::value& reference, std::span<const std::string> target, std::string_view key, int depth,
			const node_spot& spot, bool prefabs, std::vector<layer>& out)
		{
			const std::string unread = m_unread;
			const file& from = file_of(reference);
			m_unread = unread;
			if (!from.root || std::ranges::find(m_open, from.root) != m_open.end()) return;
			m_open.push_back(from.root);
			collect_layers(*from.root, target, key, from, depth + 1, spot, prefabs, out);
			m_open.pop_back();
		}

		// `prefabs` false: only the __parent chain. A component of a variant replaces the one of its base, but the records of the
		// base still come over it.
		void collect_layers(const json::object& node, std::span<const std::string> target, std::string_view key, const file& from, int depth,
			const node_spot& spot, bool prefabs, std::vector<layer>& out)
		{
			if (depth > k_max_depth) return;
			const json::value* components = node.if_contains("components");
			const json::object* list = components ? components->if_object() : nullptr;
			if (target.empty() && list && (list->contains(key) || list->contains(player_key(key)))) prefabs = false;
			if (const json::value* parent = node.if_contains("__parent")) collect_layers(*parent, target, key, depth, spot, prefabs, out);
			if (list && prefabs) {
				for (const auto& member : *list) {
					if (const json::value* reference = referred(member.value())) collect_layers(*reference, target, key, depth, spot, true, out);
				}
			}
			const json::value* children = node.if_contains("children");
			if (!target.empty() && children && children->is_array()) {
				for (const json::value& item : children->as_array()) {
					if (!item.is_object() || !same_node(text_in(item.as_object(), "__id"), target.front())) continue;
					collect_layers(item.as_object(), target.subspan(1), key, from, depth + 1, spot, prefabs, out);
				}
			}
			// In the asking file: only what is inside the node whose records are asked about.
			if (&from == &m_here && spot.path.size() - target.size() <= spot.holder) return;
			const json::value* overrides = node.if_contains("overrides");
			if (!overrides || !overrides->is_array()) return;
			layer own{ &from, {} };
			for (const json::value& item : overrides->as_array()) {
				const json::object* record = item.if_object();
				if (!record || !record->contains("target")) continue;
				const std::string_view component = text_in(*record, "component");
				if (component != key && component != player_key(key) && component != k_player_type) continue;
				if (std::ranges::equal(target_of(*record), target, same_node)) own.records.push_back(record);
			}
			if (!own.records.empty()) out.push_back(std::move(own));
		}

		const file& file_of(const json::value& reference)
		{
			static const file none{};
			std::string named = json::serialize(reference);
			try {
				const res::tag tag = m_finder.tag_of(reference);
				named = tag.string();
				if (const auto known = m_files.find(named); known != m_files.end()) return known->second;
				if (!named.ends_with(".desc")) {
					m_unread = std::format("{} is a model that was not imported: import it and choose the clip there", journal_path_text(named));
					return none;
				}
				file read;
				read.held = std::make_shared<const json::object>(m_finder.read(tag));
				read.root = read.held.get();
				if (const std::optional<std::string> path = m_finder.project_path(tag)) {
					read.path = *path;
					read.migrates = m_migrates(*path);
				}
				return m_files.emplace(named, std::move(read)).first->second;
			} catch (const std::exception& e) {
				m_unread = std::format("{} cannot be read: {}", journal_path_text(named), journal_path_text(e.what()));
				return none;
			}
		}

		std::optional<place> in_file(const json::value& reference, std::span<const std::string> target, const wanted& what, int depth)
		{
			const file& from = file_of(reference);
			// A prefab that is inside itself: the engine ignores the reference too.
			if (!from.root || std::ranges::find(m_open, from.root) != m_open.end()) return std::nullopt;
			m_open.push_back(from.root);
			std::optional<place> found = find(*from.root, target, what, from, depth + 1);
			m_open.pop_back();
			return found;
		}

		static bool matches(const wanted& what, std::string_view key, const json::value& component)
		{
			if (!what.key.empty()) return key == what.key;
			if (component.is_null()) return key == what.type;
			// A collection over a __parent without clips of its own has those of the parent.
			return component_type(key, component) == what.type && (what.type != k_collection_type || component.as_object().contains("clips"));
		}

		std::optional<place> find(const json::object& node, std::span<const std::string> target, const wanted& what, const file& from, int depth)
		{
			if (depth > k_max_depth) return std::nullopt;
			const json::value* components = node.if_contains("components");
			const json::object* list = components ? components->if_object() : nullptr;
			if (target.empty()) {
				if (what.key.empty() && text_in(node, "__type") == what.type) return place{ &node, nullptr, &node, &from };
				if (list) {
					for (const auto& member : *list) {
						if (matches(what, member.key(), member.value())) return place{ member.value().if_object(), &member.value(), &node, &from };
					}
				}
			} else if (const json::value* children = node.if_contains("children")) {
				if (children->is_object()) m_without_ids = true;
				if (const json::array* items = children->if_array()) {
					for (const json::value& item : *items) {
						if (!item.is_object() || !same_node(text_in(item.as_object(), "__id"), target.front())) continue;
						if (auto found = find(item.as_object(), target.subspan(1), what, from, depth + 1)) return found;
					}
				}
			}
			if (list) {
				for (const auto& member : *list) {
					const json::value* reference = referred(member.value());
					if (!reference) continue;
					if (auto found = in_file(*reference, target, what, depth)) return found;
				}
			}
			if (const json::value* parent = node.if_contains("__parent")) return in_file(*parent, target, what, depth);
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
		file_filter m_migrates;
		file m_here;
		bool m_clips_moved = false;
		const json::array m_no_clips;
		std::map<std::string, file> m_files;
		// The files find() is in.
		std::vector<const json::object*> m_open;
		std::string m_unread;
		bool m_without_ids = false;
	};

	json::object player_of(const json::object& controller, json::value clip)
	{
		json::object player{ { "__type", json::string(k_player_type) }, { "__version", 1 }, { "clip", std::move(clip) }, { "playing", true },
			{ "speed", 1.0 }, { "wrap", "loop" } };
		for (const auto& member : controller) {
			if (auto field = player_field(member.key(), member.value())) player[field->first] = std::move(field->second);
		}
		return player;
	}

	// One place of a file that speaks of a controller, and what becomes of it.
	struct controller_change
	{
		std::string pointer;
		// The new value there; a component also changes its key from `key` to that of a player.
		std::optional<json::value> moved;
		// The key of a component; empty for an override record.
		std::string key;
		// It waits for a clip that the step still moves.
		bool will_move = false;
		// Another record of the instance took it in.
		bool dropped = false;
		// For the report: it moved, but not as it was.
		std::string note;
		// For the report: it stays.
		std::string left;
	};

	// Everything in a file that speaks of a controller or changes a clip by its place in the old list.
	class controller_walk
	{
	public:
		controller_walk(const json::object& root, const std::string& path, model_clips& models) : m_models(models)
		{
			models.enter(root, path);
			if (text_in(root, "__type") == k_controller_type) {
				changes.push_back(stays({}, "this file is an animation controller, which no engine reads now. " + std::string(k_controller_advice)));
			}
			node(root, {}, node_spot{ &root, {} }, 0);
		}

		std::vector<controller_change> changes;
		std::vector<std::string> clip_records;

	private:
		static controller_change stays(std::string pointer, std::string why)
		{
			controller_change out;
			out.pointer = std::move(pointer);
			out.left = std::move(why);
			return out;
		}

		void any(const json::value& value, const std::string& pointer, int depth)
		{
			if (depth > k_max_depth) return;
			if (const json::array* array = value.if_array()) {
				if (!array->empty() && array->front().is_number()) return;
				for (std::size_t i = 0; i < array->size(); ++i) any((*array)[i], std::format("{}/{}", pointer, i), depth + 1);
			} else if (const json::object* object = value.if_object()) {
				node(*object, pointer, node_spot{ object, {} }, depth);
			}
		}

		void node(const json::object& object, const std::string& pointer, const node_spot& spot, int depth)
		{
			if (depth > k_max_depth) return;
			for (const auto& member : object) {
				const std::string at = pointer + "/" + escaped_token(member.key());
				if (member.key() == "components" && member.value().is_object()) {
					for (const auto& component : member.value().as_object()) {
						const std::string component_at = at + "/" + escaped_token(component.key());
						own_component(object, component.key(), component.value(), component_at, spot);
						any(component.value(), component_at, depth + 1);
					}
				} else if (member.key() == "children" && member.value().is_array()) {
					const json::array& children = member.value().as_array();
					for (std::size_t i = 0; i < children.size(); ++i) {
						const json::object* child = children[i].if_object();
						if (!child) continue;
						const std::string id[]{ std::string(text_in(*child, "__id")) };
						// Without an id no path leads to it: it is looked at by itself.
						node(*child, std::format("{}/{}", at, i), desc::parse_node_id(id[0]) ? spot.at(id) : node_spot{ child, {} }, depth + 1);
					}
				} else {
					if (member.key() == "overrides" && member.value().is_array()) records(member.value().as_array(), at, spot);
					any(member.value(), at, depth + 1);
				}
			}
		}

		void own_component(const json::object& node, std::string_view key, const json::value& component, const std::string& at, const node_spot& spot)
		{
			controller_change out;
			out.pointer = at;
			out.key = key;
			if (component.is_null()) {
				// A variant takes the controller of its base away: under its own name it would take nothing away any more.
				if (key != k_controller_type) return;
				if (!m_models.base_has_player(spot, key)) return;
				out.moved = json::value(nullptr);
				changes.push_back(std::move(out));
				return;
			}
			const std::string named = text_in(node, "name").empty() ? std::string{} : std::format(" of node '{}'", journal_path_text(text_in(node, "name")));
			const auto left = [&](std::string_view why) {
				changes.push_back(stays(at, std::format("the animation controller{} is not migrated: {}. The model plays its first clip in a loop now. {}",
					named, why, k_controller_advice)));
			};
			const json::object* controller = component.if_object();
			if (key == k_controller_type && (!controller || (!controller->contains("__type") && res::reference_from_json(component)))) {
				left("it is a reference to another file");
				return;
			}
			if (component_type(key, component) != k_controller_type) return;
			if (controller->contains("__parent")) {
				left("it takes its fields from another file");
				return;
			}
			if (holds_component(node, k_player_type)) {
				left("the node has a timeline_player_desc already");
				return;
			}
			const model_clips::answer clip = m_models.clip_of(spot, text_in(*controller, "default_animation"));
			if (clip.timeline) {
				out.moved = player_of(*controller, *clip.timeline);
				out.note = std::format("the animation controller{} is a timeline_player_desc now", named);
			} else if (clip.will_move) {
				out.will_move = true;
				out.left = std::format("the animation controller{} is not migrated: {}", named, clip.why());
			} else {
				left(clip.why());
				return;
			}
			changes.push_back(std::move(out));
		}

		void records(const json::array& list, const std::string& at, const node_spot& holder)
		{
			std::map<std::pair<std::vector<std::string>, std::string>, std::vector<std::size_t>> by_component;
			for (std::size_t i = 0; i < list.size(); ++i) {
				const json::object* record = list[i].if_object();
				if (!record || text_in(*record, "component").empty() || !record->contains("target")) continue;
				by_component[{ target_of(*record), std::string(text_in(*record, "component")) }].push_back(i);
			}
			for (const auto& [component, indices] : by_component) {
				const node_spot spot = holder.at(component.first);
				of_component(list, at, indices, spot, component.second);
			}
		}

		void of_component(const json::array& list, const std::string& at, const std::vector<std::size_t>& indices, const node_spot& spot, const std::string& key)
		{
			std::vector<const json::object*> asked;
			for (const std::size_t i : indices) asked.push_back(&list[i].as_object());
			if (std::ranges::any_of(asked, changes_old_clips) && m_models.is_collection(spot, key)) {
				for (std::size_t n = 0; n < indices.size(); ++n) {
					if (changes_old_clips(asked[n])) clip_records.push_back(std::format("{}/{}", at, indices[n]));
				}
				return;
			}
			const bool named_so = key == k_controller_type;
			const bool puts_one = std::ranges::any_of(asked, [](const json::object* record) {
				const json::value* value = record->if_contains("value");
				return value && value->is_object() && text_in(value->as_object(), "__type") == k_controller_type;
			});
			// The key of a component is its type unless someone wrote the file by hand: only an own key is worth reading prefabs.
			if (!named_so && !puts_one && key.ends_with("_desc")) return;
			const model_clips::composed before = m_models.composed_at(spot, key);
			if (before.other || (!before.exists && !named_so && !puts_one)) return;
			// Written for the player already.
			const auto for_player = [&](const json::object* record) { return !named_so && !of_controller(*record); };
			if (before.lives && std::ranges::all_of(asked, for_player)) return;
			model_clips::composed after = before;
			bool removed = false;
			for (const json::object* record : asked) {
				removed = removed || text_in(*record, "op") == "remove";
				m_models.merge(after, *record, spot);
			}
			std::vector<controller_change> made;
			for (const std::size_t i : indices) {
				controller_change change;
				change.pointer = std::format("{}/{}", at, i);
				made.push_back(std::move(change));
			}
			if (before.lives && !(removed && after.exists)) {
				for (std::size_t n = 0; n < asked.size(); ++n) {
					if (!for_player(asked[n])) field_record(*asked[n], spot, before.key, made[n]);
				}
			} else if (after.exists) {
				whole_player(*asked.front(), after, made);
			} else if (!removed) {
				const std::string_view why = after.problem.empty() ? std::string_view{ "the prefab has no animation controller" } : after.problem;
				for (controller_change& change : made) change.left = record_left(change.pointer, why);
			}
			for (controller_change& change : made) {
				if (change.moved || change.will_move || change.dropped || !change.left.empty()) changes.push_back(std::move(change));
			}
		}

		static bool changes_old_clips(const json::object* record)
		{
			const json::value* version = record->if_contains("version");
			if (version && version->is_number() && version->to_number<double>() >= 2.0) return false;
			const json::value* value = record->if_contains("value");
			return text_in(*record, "path").starts_with("/clips") || (value && value->is_object() && value->as_object().contains("clips"));
		}

		static std::string record_left(std::string_view pointer, std::string_view why)
		{
			return std::format("the change of an animation controller at {} stays as it is and does nothing: {}. {}", pointer, why, k_controller_advice);
		}

		// The prefab has a player: a record changes in it what it changed in the controller, and nothing else.
		void field_record(const json::object& record, const node_spot& spot, std::string_view key, controller_change& out)
		{
			json::object made = record;
			made["component"] = json::string(key);
			const std::string_view path = text_in(record, "path");
			if (text_in(record, "op") == "remove") {
				if (!path.empty()) out.left = record_left(out.pointer, "it removes one field");
				else if (text_in(record, "component") != key) out.moved = std::move(made);
				return;
			}
			const json::value* value = record.if_contains("value");
			json::object written;
			if (!path.empty()) {
				if (value) written[path.substr(1)] = *value;
			} else if (value && value->is_object()) {
				written = value->as_object();
			}
			json::object changed;
			if (written.contains("__type")) changed["__type"] = json::string(k_player_type);
			for (const auto& member : written) {
				if (member.key() == "default_animation" && member.value().is_string()) {
					const model_clips::answer clip = m_models.clip_of(spot, std::string_view{ member.value().as_string() });
					if (!clip.timeline) {
						out.will_move = clip.will_move;
						out.left = record_left(out.pointer, clip.why());
						return;
					}
					changed["clip"] = *clip.timeline;
				} else if (auto field = player_field(member.key(), member.value())) {
					changed[field->first] = std::move(field->second);
				}
			}
			if (changed.empty()) {
				out.left = record_left(out.pointer, "it changes no field a player has");
				return;
			}
			if (made.contains("version")) made["version"] = 1;
			if (path.empty()) {
				made["value"] = std::move(changed);
			} else {
				made["path"] = std::format("/{}", std::string_view{ changed.begin()->key() });
				made["value"] = json::value(changed.begin()->value());
			}
			out.moved = std::move(made);
		}

		// The prefab gets no player, or one without all that was changed on the way here: a record with a few fields would make a
		// player without a clip, or lose those changes. The records become one that says the whole player.
		void whole_player(const json::object& first, const model_clips::composed& player, std::vector<controller_change>& out)
		{
			if (!player.problem.empty() || !player.clip.timeline) {
				for (controller_change& change : out) {
					change.will_move = player.problem.empty() && player.clip.will_move;
					change.left = record_left(change.pointer, player.problem.empty() ? player.clip.why() : player.problem);
				}
				return;
			}
			json::object value{ { "__type", json::string(k_player_type) }, { "__version", 1 }, { "clip", *player.clip.timeline } };
			for (const auto& member : player.fields) value[member.key()] = member.value();
			out.front().moved = json::object{ { "target", first.at("target") }, { "component", json::string(k_player_type) }, { "path", "" },
				{ "value", std::move(value) }, { "version", 1 } };
			out.front().note = std::format("the instance changed at {} has a whole timeline_player_desc of its own now: its prefab gives it none with its values",
				out.front().pointer);
			for (std::size_t i = 1; i < out.size(); ++i) out[i].dropped = true;
		}

		model_clips& m_models;
	};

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

	std::string_view parent_pointer(std::string_view pointer)
	{
		return pointer.substr(0, pointer.rfind('/'));
	}

	// Makes players of the controllers and of the records that change them, after the clips of every file have moved: an
	// instance names a clip of another file.
	void move_controllers(project_step_context& context, const std::string& path, model_clips& models)
	{
		json::value root = parsed(context, path);
		controller_walk walk(root.as_object(), path, models);
		bool changed = false;
		std::set<std::string> thinned;
		// The keys change last: the pointers of the records do not go through a component that changes its key.
		std::stable_partition(walk.changes.begin(), walk.changes.end(), [](const controller_change& change) { return change.key.empty(); });
		for (controller_change& change : walk.changes) {
			if (!change.note.empty()) context.warn(std::format("{}: {}", path, change.note));
			if (change.dropped) {
				root.at_pointer(change.pointer) = nullptr;
				thinned.emplace(parent_pointer(change.pointer));
			} else if (!change.moved) {
				context.warn(std::format("{}: {}", path, change.left));
				continue;
			} else if (change.key.empty()) {
				root.at_pointer(change.pointer) = std::move(*change.moved);
			} else {
				json::object& components = root.at_pointer(parent_pointer(change.pointer)).as_object();
				components.erase(change.key);
				components[player_key(change.key)] = std::move(*change.moved);
			}
			changed = true;
		}
		// Last, as it moves what the pointers above name.
		for (auto list = thinned.rbegin(); list != thinned.rend(); ++list) {
			json::array& all = root.at_pointer(*list).as_array();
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
		collect_clips(root, {}, nullptr, name_of(path), clips, 0);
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

prj::migration::anim_clips_state prj::migration::anim_clips_of(const json::object& root, const std::string& path, const desc_finder& finder,
	const std::function<bool(const std::string&)>& migrates)
{
	anim_clips_state state;
	std::vector<inline_clip> clips;
	collect_clips(root, {}, nullptr, name_of(path), clips, 0);
	const auto add_left = [&state](std::string text) { state.left += (state.left.empty() ? "" : "; ") + std::move(text); };
	for (const inline_clip& clip : clips) {
		if (clip.problem.empty()) state.convertible = true;
		else add_left(std::format("clip '{}' stays inside this file and will not play: {}. {}", journal_path_text(clip.name), clip.problem, k_clip_advice));
	}
	model_clips models(finder, migrates, false);
	const controller_walk walk(root, path, models);
	for (const controller_change& change : walk.changes) {
		if (change.moved || change.will_move || change.dropped) state.convertible = true;
		else add_left(change.left);
	}
	for (const std::string& pointer : walk.clip_records) {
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
	std::set<std::string, std::less<>> migrated;
	for (const scanned_file& file : context.scan.files) {
		if (file.inline_clips) migrated.insert(file.path);
	}
	model_clips models(finder, [&migrated](const std::string& path) { return migrated.contains(path); }, true);
	for (const scanned_file& file : context.scan.files) {
		if (file.inline_clips && context.assets.assets().contains(file.path)) move_controllers(context, file.path, models);
	}
	context.warn(std::format("{} animation clips refer to a .anim.desc, {} not migrated", total.moved, total.left));
}
