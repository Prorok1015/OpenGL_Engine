#include "edt_reimport_impact.h"
#include <snk/common/logger/engine_log.h>
#include <snk/desc/adapters/desc_adapter_t.h>
#include <snk/desc/desc_node_id.h>
#include <snk/desc/desc_system.h>
#include <snk/scene/adapters/scn_worldwrap_adapter.h>
#include <snk/scene/level/scn_level_desc.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/level/scn_world_desc.h>
#include <snk/scene/level/scn_world_display_desc.h>
#include <snk/scene/scn_screen_anchor_desc.h>
#include <snk/scene/scn_timeline_desc.h>
#include <snk/scene/scn_timeline_player_desc.h>
#include <boost/json.hpp>
#include <algorithm>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string_view>
#include <unordered_set>
#include <utility>

namespace json = boost::json;

namespace
{
	using prefab_node = scn::prefab_desc::prefab_node;
	using edt::reimport_impact::file_losses;

	constexpr int k_max_depth = 32;
	constexpr std::string_view k_probe_prefix = "memory://editor/reimport_probe/";

	// The project as it loads now, or as it would over the planned prefab.
	struct project_view {
		const scn::ecs_assembler& assembler;
		res::resource_system& resources;

		std::shared_ptr<const desc::desc_base> load(const res::tag& file) const
		{
			auto handle = resources.require_sync<desc::desc_base>(file);
			return handle.is_ready() ? handle.get() : nullptr;
		}
	};

	struct stop_on_exit {
		res::resource_system& resources;
		~stop_on_exit() { resources.stop_loading(); }
	};

	struct root {
		std::string world{};
		const prefab_node* node = nullptr;
		std::shared_ptr<const desc::desc_base> keeps{};
	};

	// A level's worlds that are files of their own are counted there, not in the level.
	std::vector<root> roots_of(const std::shared_ptr<const desc::desc_base>& loaded, const std::unordered_set<res::tag>& files,
		bool& complete)
	{
		std::vector<root> out;
		if (const auto level = std::dynamic_pointer_cast<const scn::level_desc>(loaded)) {
			for (const auto& handle : level->get_worlds()) {
				const auto world = handle.get_sync();
				if (!world) {
					complete = false;
					continue;
				}
				if (files.contains(handle.get_tag())) continue;
				out.push_back({ std::string(world->get_name()), &world->get_root(), world });
			}
		} else if (const auto world = std::dynamic_pointer_cast<const scn::world_desc>(loaded)) {
			out.push_back({ std::string(world->get_name()), &world->get_root(), world });
		} else if (const auto prefab = std::dynamic_pointer_cast<const scn::prefab_desc>(loaded)) {
			out.push_back({ {}, &prefab->get_root(), prefab });
		}
		return out;
	}

	const prefab_node* child_of(const prefab_node& node, std::uint64_t id)
	{
		const auto found = std::ranges::find(node.children, id, &prefab_node::node_id);
		return found == node.children.end() ? nullptr : &*found;
	}

	// `node` with the content it instantiates; `node` itself when it instantiates none. The records that find nothing are
	// taken off first: expanding would log each as skipped, and for the planned prefab nothing has been written yet.
	const prefab_node& expanded(const project_view& view, const prefab_node& node, prefab_node& storage)
	{
		res::tag source;
		std::optional<prefab_node> trimmed;
		if (!node.overrides.empty()) {
			const std::vector<scn::stale_override> stale = scn::find_stale_records(view.assembler, node);
			for (auto it = stale.rbegin(); it != stale.rend(); ++it) {
				if (it->why != scn::stale_override::reason::node_gone && it->why != scn::stale_override::reason::component_gone) continue;
				if (!trimmed) trimmed = node;
				trimmed->overrides.erase(trimmed->overrides.begin() + static_cast<std::ptrdiff_t>(it->index));
			}
		}
		const bool made = scn::expand_instance(view.assembler, trimmed ? *trimmed : node, storage, source);
		if (made) return storage;
		return node;
	}

	bool resolves(const project_view& view, const prefab_node& from, std::span<const std::uint64_t> path)
	{
		prefab_node storage;
		const prefab_node* at = &expanded(view, from, storage);
		for (const std::uint64_t id : path) {
			const prefab_node* child = child_of(*at, id);
			if (!child) return false;
			prefab_node next;
			// Copied out first: `child` may point into `storage`.
			prefab_node opened = expanded(view, *child, next);
			storage = std::move(opened);
			at = &storage;
		}
		return true;
	}

	std::optional<std::vector<std::uint64_t>> ids_of(const json::value* value)
	{
		const json::array* path = value ? value->if_array() : nullptr;
		if (!path || path->empty()) return std::nullopt;
		std::vector<std::uint64_t> ids;
		for (const json::value& entry : *path) {
			if (entry.is_uint64()) {
				ids.push_back(entry.as_uint64());
			} else if (entry.is_int64()) {
				ids.push_back(static_cast<std::uint64_t>(entry.as_int64()));
			} else if (entry.is_string()) {
				const std::optional<std::uint64_t> id = desc::parse_node_id(entry.as_string());
				if (!id) return std::nullopt;
				ids.push_back(*id);
			} else {
				return std::nullopt;
			}
		}
		return ids;
	}

	std::string_view text_of(const json::value* value)
	{
		return value && value->is_string() ? std::string_view(value->as_string()) : std::string_view{};
	}

	std::optional<res::tag> reference_of(const json::value* value)
	{
		if (const json::object* object = value ? value->if_object() : nullptr) value = object->if_contains("path");
		const std::string_view text = text_of(value);
		if (text.empty()) return std::nullopt;
		return res::tag{ std::string(text) };
	}

	// The references a file holds into the trees it places, compared between the two views.
	class reference_walk
	{
	public:
		reference_walk(const project_view& now, const project_view& next, const std::vector<root>& roots,
			const std::vector<root>& next_roots, const std::unordered_set<res::tag>& rewritten)
			: m_now(now), m_next(next), m_roots(roots), m_next_roots(next_roots), m_rewritten(rewritten) {}

		// Keys of the references that are lost: one per place, whatever the number of instances that show it.
		std::set<std::string> lost;

		void walk(std::size_t world, const prefab_node& node, const prefab_node* next_node, const std::string& at, int depth)
		{
			if (depth > k_max_depth) return;
			prefab_node storage;
			const prefab_node& full = expanded(m_now, node, storage);
			for (const auto& [key, held] : full.components) {
				check(world, node, next_node, held, at + "/" + key);
			}
			prefab_node next_storage;
			const prefab_node* next_full = next_node ? &expanded(m_next, *next_node, next_storage) : nullptr;
			for (const prefab_node& child : full.children) {
				walk(world, child, next_full ? child_of(*next_full, child.node_id) : nullptr,
					std::format("{}/{}", at, desc::format_node_id(child.node_id)), depth + 1);
			}
		}

	private:
		void count(const prefab_node& from, const prefab_node* next_from, std::span<const std::uint64_t> path, std::string key)
		{
			if (resolves(m_now, from, path) && !(next_from && resolves(m_next, *next_from, path))) lost.insert(std::move(key));
		}

		void count_from_world(std::size_t own, std::string_view world, const json::value* path, const std::string& key)
		{
			const auto ids = ids_of(path);
			if (!ids) return;
			for (std::size_t i = 0; i < m_roots.size() && i < m_next_roots.size(); ++i) {
				if (world.empty() ? i != own : m_roots[i].world != world) continue;
				count(*m_roots[i].node, m_next_roots[i].node, *ids, key);
			}
		}

		void check(std::size_t world, const prefab_node& node, const prefab_node* next_node,
			const scn::prefab_desc::prefab_comp_node& held, const std::string& at)
		{
			std::shared_ptr<const desc::desc_base> parent;
			if (held.parent_desc.is_valid()) parent = m_now.load(held.parent_desc.get_tag());
			const std::string type = held.type_name.empty() && parent ? std::string{ parent->get_type() } : held.type_name;
			if (type.empty() || type == scn::world_desc::__type || type == scn::prefab_desc::__type) return;
			const json::object values = scn::compose_component_json(held, parent.get(), m_now.assembler.get_desc_system());
			if (type == scn::screen_anchor_desc::__type) {
				count_from_world(world, text_of(values.if_contains("target_context")), values.if_contains("target_path"), at);
			} else if (type == scn::world_display_desc::__type) {
				const std::string_view shown = text_of(values.if_contains("world"));
				if (!shown.empty()) count_from_world(world, shown, values.if_contains("camera"), at);
			} else if (type == scn::timeline_player_desc::__type) {
				check_clip(node, next_node, values.if_contains("clip"));
			} else {
				check_entity_refs(world, values, at, 0);
			}
		}

		void check_clip(const prefab_node& node, const prefab_node* next_node, const json::value* named)
		{
			const std::optional<res::tag> clip = reference_of(named);
			if (!clip || m_rewritten.contains(*clip)) return;
			const auto timeline = std::dynamic_pointer_cast<const scn::timeline_desc>(m_now.load(*clip));
			if (!timeline) return;
			for (std::size_t i = 0; i < timeline->tracks.size(); ++i) {
				std::vector<std::uint64_t> path;
				for (const std::string& text : timeline->tracks[i].target) {
					const std::optional<std::uint64_t> id = desc::parse_node_id(text);
					if (id) path.push_back(*id);
				}
				count(node, next_node, path, std::format("{}#{}", clip->view(), i));
			}
		}

		// ecs::entity_ref: {context, path}, however deep a component holds it.
		void check_entity_refs(std::size_t world, const json::value& value, const std::string& at, int depth)
		{
			if (depth > k_max_depth) return;
			if (const json::object* object = value.if_object()) {
				const json::value* context = object->if_contains("context");
				const json::value* path = object->if_contains("path");
				if (object->size() == 2 && context && context->is_string() && path && path->is_array()) {
					count_from_world(world, context->as_string(), path, at);
					return;
				}
				for (const auto& field : *object) {
					check_entity_refs(world, field.value(), std::format("{}.{}", at, std::string_view(field.key())), depth + 1);
				}
			} else if (const json::array* items = value.if_array()) {
				for (std::size_t i = 0; i < items->size(); ++i) {
					check_entity_refs(world, (*items)[i], std::format("{}[{}]", at, i), depth + 1);
				}
			}
		}

		const project_view& m_now;
		const project_view& m_next;
		const std::vector<root>& m_roots;
		const std::vector<root>& m_next_roots;
		const std::unordered_set<res::tag>& m_rewritten;
	};

	std::size_t lost_records(const project_view& now, const project_view& next, const res::tag& file,
		const prefab_node& node, const prefab_node* next_node, bool& complete, int depth)
	{
		if (depth > k_max_depth) return 0;
		std::size_t lost = 0;
		if (!node.overrides.empty()) {
			std::vector<scn::stale_override> unjudged;
			std::set<std::size_t> stale_now;
			for (const scn::stale_override& stale : scn::find_stale_records(now.assembler, node, file, unjudged)) {
				stale_now.insert(stale.index);
			}
			if (!next_node) {
				lost += node.overrides.size() - stale_now.size();
			} else {
				std::vector<scn::stale_override> unjudged_next;
				std::set<std::size_t> newly;
				for (const scn::stale_override& stale : scn::find_stale_records(next.assembler, *next_node, file, unjudged_next)) {
					if (!stale_now.contains(stale.index)) newly.insert(stale.index);
				}
				lost += newly.size();
				if (unjudged_next.size() > unjudged.size()) complete = false;
			}
			if (!unjudged.empty()) complete = false;
		}
		for (const prefab_node& child : node.children) {
			lost += lost_records(now, next, file, child, next_node ? child_of(*next_node, child.node_id) : nullptr, complete, depth + 1);
		}
		return lost;
	}

	std::optional<json::value> file_json(res::resource_system& resources, const res::tag& file)
	{
		const auto raw = resources.fetch_data(file);
		if (!raw) return std::nullopt;
		raw->wait();
		if (!raw->is_ready()) return std::nullopt;
		json::parse_options options;
		options.max_depth = 128;
		boost::system::error_code ec;
		json::value parsed = json::parse(std::string_view(reinterpret_cast<const char*>(raw->data.data()), raw->data.size()),
			ec, {}, options);
		if (ec) return std::nullopt;
		return parsed;
	}

	// A file over a __parent (a variant) addresses its base by a tree of ids, not by paths.
	class entry_walk
	{
	public:
		entry_walk(const project_view& now, const project_view& next, const prefab_node& base, const prefab_node& next_base)
			: m_now(now), m_next(next), m_base(base), m_next_base(next_base) {}

		std::size_t lost_in(const json::object& node, std::vector<std::uint64_t>& path, int depth) const
		{
			if (depth > k_max_depth) return 0;
			std::size_t lost = 0;
			const json::value* children = node.if_contains("children");
			if (!children || !children->is_array()) return 0;
			for (const json::value& entry : children->as_array()) {
				const json::object* child = entry.if_object();
				if (!child || child->contains("__new")) continue;
				const std::optional<std::uint64_t> id = desc::parse_node_id(text_of(child->if_contains("__id")));
				if (!id) continue;
				path.push_back(*id);
				if (resolves(m_now, m_base, path) && !resolves(m_next, m_next_base, path)) {
					++lost;
				} else {
					lost += lost_in(*child, path, depth + 1);
				}
				path.pop_back();
			}
			return lost;
		}

		// Components of the base's root that the new base has no longer on its root.
		std::size_t lost_root_components(const json::object& file) const
		{
			const json::value* components = file.if_contains("components");
			if (!components || !components->is_object()) return 0;
			prefab_node storage;
			prefab_node next_storage;
			const prefab_node& base = expanded(m_now, m_base, storage);
			const prefab_node& next_base = expanded(m_next, m_next_base, next_storage);
			return static_cast<std::size_t>(std::ranges::count_if(components->as_object(), [&](const auto& component) {
				const std::string key(component.key());
				return base.components.contains(key) && !next_base.components.contains(key);
			}));
		}

	private:
		const project_view& m_now;
		const project_view& m_next;
		const prefab_node& m_base;
		const prefab_node& m_next_base;
	};

	std::size_t lost_entries(const project_view& now, const project_view& next, const res::tag& file)
	{
		const std::optional<json::value> text = file_json(now.resources, file);
		const json::object* object = text ? text->if_object() : nullptr;
		const std::optional<res::tag> parent = object ? reference_of(object->if_contains("__parent")) : std::nullopt;
		if (!parent) return 0;
		const auto base = std::dynamic_pointer_cast<const scn::prefab_desc>(now.load(*parent));
		const auto next_base = std::dynamic_pointer_cast<const scn::prefab_desc>(next.load(*parent));
		if (!base || !next_base) return 0;
		const entry_walk walk(now, next, base->get_root(), next_base->get_root());
		std::vector<std::uint64_t> path;
		return walk.lost_in(*object, path, 0) + walk.lost_root_components(*object);
	}

	file_losses losses_of(const project_view& now, const project_view& next, const res::tag& file,
		const std::unordered_set<res::tag>& files, const std::unordered_set<res::tag>& rewritten, bool& complete)
	{
		file_losses out{ file };
		const auto loaded = now.load(file);
		const auto reloaded = next.load(file);
		if (!loaded || !reloaded) {
			complete = false;
			return out;
		}
		const std::vector<root> roots = roots_of(loaded, files, complete);
		const std::vector<root> next_roots = roots_of(reloaded, files, complete);
		reference_walk references(now, next, roots, next_roots, rewritten);
		for (std::size_t i = 0; i < roots.size(); ++i) {
			const prefab_node* next_node = i < next_roots.size() ? next_roots[i].node : nullptr;
			out.edits += lost_records(now, next, file, *roots[i].node, next_node, complete, 0);
			references.walk(i, *roots[i].node, next_node, std::to_string(i), 0);
		}
		out.edits += lost_entries(now, next, file);
		out.references = references.lost.size();
		return out;
	}
}

edt::reimport_impact::referrers edt::reimport_impact::collect_referrers(const res::tag& model,
	const std::function<usage_report(const res::tag&)>& find)
{
	referrers out;
	std::unordered_set<res::tag> seen{ model };
	std::vector<res::tag> queue{ model };
	for (std::size_t i = 0; i < queue.size(); ++i) {
		const res::tag asset = queue[i];
		const usage_report used = find(asset);
		if (!used.complete || !used.skipped.empty()) out.complete = false;
		for (const asset_usage& usage : used.items) {
			if (!usage.file.starts_with("res://") || !usage.file.ends_with(".desc")) continue;
			const res::tag file{ usage.file };
			if (!seen.insert(file).second) continue;
			queue.push_back(file);
			out.files.push_back(file);
		}
	}
	std::ranges::sort(out.files, {}, [](const res::tag& file) { return file.string(); });
	return out;
}

edt::reimport_impact::report edt::reimport_impact::find_losses(const scn::ecs_assembler& assembler,
	res::resource_system& writable, const request& asked)
{
	report out;
	res::resource_system& current = assembler.get_resource_system();

	// A layer of its own: it loads every desc again, with the planned prefab pinned over the model's.
	res::resource_system planned_resources(current);
	desc::desc_system planned_descs(planned_resources, &assembler.get_desc_system());
	planned_resources.registrate_adapter<core::desc::desc_adapter_t>(core::desc::desc_adapter_t::INFO,
		std::ref(planned_resources), std::ref(planned_descs));
	planned_resources.registrate_adapter<scn::worldwrap_adapter>(scn::worldwrap_adapter::INFO,
		std::ref(planned_resources), std::ref(planned_descs));
	const scn::ecs_assembler planned_assembler(planned_descs, planned_resources, &assembler);
	// The layer's loads read `planned_descs`, which goes before the layer does.
	const stop_on_exit stop{ planned_resources };

	static std::uint64_t probes = 0;
	const res::tag probe{ std::format("{}{}/planned.prefab.desc", k_probe_prefix, ++probes) };
	writable.store(probe, std::vector<std::byte>(asked.planned.begin(), asked.planned.end()));
	auto planned = planned_resources.require_sync<scn::prefab_desc>(probe);
	const bool usable = planned.is_ready() && planned_resources.exists(asked.model);
	if (usable) {
		scn::prefab_desc pinned;
		planned.get()->copy_to(pinned);
		planned_resources.pin_resource(asked.model, std::move(pinned));
	}
	writable.erase(probe);
	if (!usable) {
		egLOG_WARN("Editor/Import", "the re-import of '{}' cannot be checked: the new prefab does not load", asked.model.view());
		out.complete = false;
		return out;
	}

	const project_view now{ assembler, current };
	const project_view next{ planned_assembler, planned_resources };
	const std::unordered_set<res::tag> files(asked.referrers.begin(), asked.referrers.end());
	const std::unordered_set<res::tag> rewritten(asked.rewritten.begin(), asked.rewritten.end());
	for (const res::tag& file : asked.referrers) {
		if (rewritten.contains(file)) continue;
		const file_losses losses = losses_of(now, next, file, files, rewritten, out.complete);
		if (losses.edits + losses.references > 0) out.files.push_back(losses);
	}
	return out;
}

std::string edt::reimport_impact::describe(const report& found)
{
	const std::string_view partial = found.complete ? ""
		: " The list may be incomplete: some files could not be read or judged.";
	if (found.files.empty()) {
		return std::format("No edit or reference in the project's other files was found to lose its node.{}", partial);
	}
	std::string out = "These files hold edits and references that will not find their nodes (counted from the files on disk):";
	for (const file_losses& losses : found.files) {
		out += std::format("\n  {}: edits {}, references {}", losses.file.view(), losses.edits, losses.references);
	}
	out += std::format("\nMove such edits before the re-import, or make them again after it: nothing is rewritten.{}", partial);
	return out;
}
