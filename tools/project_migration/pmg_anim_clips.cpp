#include "pmg_anim_clips.h"
#include "pmg_anim_players.h"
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
#include <snk/resource/res_path_sanitize.h>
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
	constexpr std::string_view k_clip_suffix = ".anim.desc";

	using node_targets = std::map<std::string, std::vector<std::string>, std::less<>>;

	// A clip that is still written inside a desc: where, and the .anim.desc it makes or why it makes none.
	struct inline_clip
	{
		std::string pointer;
		std::string name;
		std::string file_text;
		std::vector<std::string> skipped_nodes;
		// The channel of the model's root, which did not move the model in this file.
		std::string left_root;
		// What the step wrote while it gave that channel to the root: an import of 0.3 left this file beside the prefab.
		std::string earlier_text;
		std::string problem;
	};

	std::string_view name_of(std::string_view path)
	{
		return path.substr(path.rfind('/') + 1);
	}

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
		inline_clip out{ std::move(pointer), std::string(name), {}, {}, {}, {}, {} };
		if (!clip.is_object()) {
			out.problem = "it refers to a clip file, which is not converted";
			return out;
		}
		if (!node) {
			out.problem = "it is not on a node of this file, so the nodes it moves are not known";
			return out;
		}
		const std::string stem = scn::clip_timeline_stem(name_of(owner_file), name);
		if (stem.empty()) {
			out.problem = "no file name of it fits beside this file";
			return out;
		}
		const std::string file = std::format("{}{}{}", owner_file.substr(0, owner_file.rfind('/') + 1), stem, k_clip_suffix);
		if (const std::string refused = res::portable_path_problem(file); !refused.empty()) {
			out.problem = std::format("no file can be named beside this one: {}", refused);
			return out;
		}
		if (has_no_ids_yet(*node)) return out;
		node_targets targets;
		// 0.3 found the node of a channel by name. The engine keeps no name on the root of a file (only its id is made of
		// the model's), so the root's channel never played there and is left out (#2107); a named node's own channel did.
		if (const json::value* channels = clip.as_object().if_contains("channels"); channels && channels->is_object()) {
			const std::string_view own = out.pointer.starts_with("/components/") ? std::string_view{} : text_in(*node, "name");
			for (const auto& channel : channels->as_object()) {
				if (!own.empty() && channel.key() == own) {
					targets.emplace(std::string(own), std::vector<std::string>{});
				} else if (desc::parse_node_id(text_in(*node, "__id")) == desc::derive_node_id(channel.key())) {
					out.left_root = channel.key();
				}
			}
		}
		// As the step wrote it before, the root first: the file of an import of 0.3 is told by it.
		const std::string root_channel = out.left_root;
		node_targets with_the_root;
		if (!root_channel.empty()) {
			with_the_root.emplace(root_channel, std::vector<std::string>{});
			collect_targets(*node, {}, with_the_root, 0);
		}
		collect_targets(*node, {}, targets, 0);
		if (!out.left_root.empty()) {
			// A node below of the root's name is what the channel moved.
			if (targets.contains(out.left_root)) out.left_root.clear();
		}
		const auto target_of = [&targets](std::string_view node_name) -> std::optional<std::vector<std::string>> {
			const auto found = targets.find(node_name);
			return found == targets.end() ? std::nullopt : std::optional{ found->second };
		};
		const std::vector<std::byte> bytes = scn::timeline_file_of_clip(clip.as_object(), target_of, res::max_json_bytes, out.problem, out.skipped_nodes);
		if (!out.problem.empty()) return out;
		const json::value* channels = clip.as_object().if_contains("channels");
		if (channels && channels->is_object() && !channels->as_object().empty() && out.skipped_nodes.size() == channels->as_object().size()) {
			out.problem = out.left_root.empty() || out.skipped_nodes.size() > 1 ? "none of the nodes it moves is in this file"
				: "it moves only the model's root, which did not move in this prefab in 0.3; import the model again to get this animation";
			return out;
		}
		std::erase(out.skipped_nodes, out.left_root);
		out.file_text.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
		if (!root_channel.empty()) {
			std::string problem;
			std::vector<std::string> skipped;
			const std::vector<std::byte> earlier = scn::timeline_file_of_clip(clip.as_object(),
				[&with_the_root](std::string_view node_name) -> std::optional<std::vector<std::string>> {
					const auto found = with_the_root.find(node_name);
					return found == with_the_root.end() ? std::nullopt : std::optional{ found->second };
				}, res::max_json_bytes, problem, skipped);
			if (problem.empty()) out.earlier_text.assign(reinterpret_cast<const char*>(earlier.data()), earlier.size());
		}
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
			last_kept_changed = false;
			for (int n = 1; n < k_max_numbered; ++n) {
				const std::string name = n == 1 ? std::format("{}{}", stem, k_clip_suffix) : std::format("{}_{}{}", stem, n, k_clip_suffix);
				if (!m_context.assets.assets().contains(m_folder + name)) break;
				if (m_taken.contains(name)) continue;
				const std::string held = m_context.files.read(m_folder + name);
				if (held == clip.file_text) return refer(name, false);
				// Untouched since the import: it moves the root, which the game of 0.3 did not.
				if (!clip.earlier_text.empty() && held == clip.earlier_text && m_made.contains(name)) {
					m_context.files.write(m_folder + name, clip.file_text);
					json::value rewritten = refer(name, false);
					last_note = std::format("{}{}, written again without the root's movement", m_folder, name);
					return rewritten;
				}
				if (!changed && m_made.contains(name)) changed = name;
			}
			if (changed) return refer(*changed, true);
			return create(stem, clip, problem);
		}

		std::string last_note;
		// The last file_of kept a file of the import that someone changed.
		bool last_kept_changed = false;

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
			last_kept_changed = changed;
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
		collect_clips(root, {}, nullptr, path, clips, 0);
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
			if (!clip.left_root.empty() && files.last_kept_changed) {
				context.warn(std::format("{}: that file may still move the model's root '{}', and so the instance", where(path, clip),
					journal_path_text(clip.left_root)));
			} else if (!clip.left_root.empty()) {
				context.warn(std::format("{}: the movement of the model's root '{}' is left out: 0.3 moved it only in a level node of that name; import the model "
					"again to get it",
					where(path, clip), journal_path_text(clip.left_root)));
			}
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

prj::migration::prepared_clips prj::migration::prepare_clips(json::value root, const std::string& path)
{
	prepared_clips out;
	std::vector<inline_clip> clips;
	collect_clips(root, {}, nullptr, path, clips, 0);
	for (const inline_clip& clip : clips) {
		if (!clip.problem.empty()) {
			out.left.push_back(std::format("clip '{}' stays inside this file and will not play: {}. {}", journal_path_text(clip.name), clip.problem, k_clip_advice));
			continue;
		}
		out.convertible = true;
		root.at_pointer(clip.pointer) = json::object{ { "name", clip.name }, { "timeline", std::format("res://{}#{}{}", path, clip.pointer, k_clip_suffix) } };
	}
	out.root = std::move(root);
	return out;
}

bool prj::migration::anim_clips_needed(const scan_result& scan)
{
	return std::ranges::any_of(scan.files, &scanned_file::inline_clips);
}

void prj::migration::anim_clips_apply(project_step_context& context)
{
	file_outcome total;
	std::set<std::string, std::less<>> migrated;
	for (const scanned_file& file : context.scan.files) {
		if (!file.inline_clips) continue;
		migrated.insert(file.path);
		const file_outcome done = move_clips(context, file.path);
		total.moved += done.moved;
		total.left += done.left;
	}
	const desc_finder finder(context.assets, [&context](const std::string& path) { return context.files.read(path); });
	anim::player_planner planner(finder, { [&context](const std::string& path) { return parsed(context, path); },
		[&migrated](const std::string& path) { return migrated.contains(path); }, true, context.scan, {} });
	// Every plan stands on the files as they were: none is written before all are made.
	std::map<std::string, anim::players_plan> plans;
	for (const std::string& path : migrated) {
		if (context.assets.assets().contains(path)) plans.emplace(path, planner.plan(path));
	}
	for (const auto& [path, plan] : plans) {
		for (const std::string& note : plan.notes) context.warn(std::format("{}: {}", path, note));
		for (const std::string& left : plan.left) context.warn(std::format("{}: {}", path, left));
		if (plan.changed) save(context, path, *plan.changed);
	}
	context.warn(std::format("{} animation clips refer to a .anim.desc, {} not migrated", total.moved, total.left));
}
