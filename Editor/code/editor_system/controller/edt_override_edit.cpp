#include "edt_override_edit.h"
#include "edt_node_transform.h"
#include "edt_prefab_document.h"
#include <snk/common/engine_assert.h>
#include <format>
#include <snk/desc/desc_schema_ops.h>
#include "edt_reference.h"
#include <snk/model_codec/scn_glm_json_convert.h>
#include <snk/common/logger/engine_log.h>
#include <snk/desc/desc_json_ops.h>
#include <snk/desc/desc_schema.h>
#include <snk/desc/desc_system.h>
#include <snk/resource/res_diagnostics.h>
#include <snk/resource/res_system.h>
#include <snk/scene/level/scn_override_record.h>
#include <snk/scene/level/scn_world_desc.h>
#include "edt_scene_document.h"
#include <snk/editor/edt_editor_services.h>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <glm/gtc/quaternion.hpp>
#include <glm/gtx/euler_angles.hpp>
#include <ranges>
#include <vector>

namespace json = boost::json;

namespace
{
	using prefab_node = scn::prefab_desc::prefab_node;

	bool same_target(const scn::override_record& record, std::span<const uint64_t> target, const std::string& component)
	{
		// remove / add_node records are not edits of the inspector and must survive its writes and resets
		return record.op == scn::override_op::set && record.component == component && std::ranges::equal(record.target, target);
	}

	// Euler triples such as 270 and -90 are one orientation; compare orientations, not angles.
	bool same_rotation(const glm::vec3& a, const glm::vec3& b)
	{
		auto orientation = [] (const glm::vec3& deg) {
			return glm::quat_cast(glm::yawPitchRoll(glm::radians(deg.y), glm::radians(deg.x), glm::radians(deg.z)));
		};
		return edt::same_orientation(orientation(a), orientation(b));
	}

	bool same_value(const json::value& a, const json::value& b)
	{
		if (a.is_number() && b.is_number()) {
			return a.to_number<double>() == b.to_number<double>();
		}
		return a == b;
	}

	void erase_records(prefab_node& owner, std::span<const uint64_t> target, const std::string& component)
	{
		std::erase_if(owner.overrides, [&] (const scn::override_record& r) { return same_target(r, target, component); });
	}

	// Inline descs inside inline descs: deeper than any shipped data.
	constexpr int k_max_depth = 8;

	bool is_reference(const json::value& value)
	{
		return edt::is_reference_object(value) && edt::reference_object_problem(value.as_object()).empty();
	}

	bool is_tag_kind(desc::field_kind kind)
	{
		return kind == desc::field_kind::res_tag || kind == desc::field_kind::desc_ref;
	}

	std::string token_of(const json::string& key)
	{
		return res::json_pointer_token(std::string_view(key.data(), key.size()));
	}

	// `find` gives the schema of a type name: a desc system's, or a registry's.
	template<class Find>
	void collect_whole(const Find& find, const desc::type_schema& schema, const json::value& base, const json::value& edited,
		const std::string& at, std::vector<std::string>& out, int depth)
	{
		if (depth >= k_max_depth) return;
		const auto whole_or_into = [&](const json::value& held, const std::string& where, const auto& into) {
			const json::value* was = desc::json_pointer_get(base, where);
			// An inline desc where the base has a tag, a reference or nothing is ONE value too (EPIC-82 8.1: the record of an embedded material is a
			// single `set /material`): merged key by key it would put an object into a string, and the next edit of the component would lose the record.
			const json::value* type = held.is_object() ? held.as_object().if_contains("__type") : nullptr;
			const bool inline_desc = type && type->is_string();
			const bool base_is_inline = was && was->is_object() && !is_reference(*was);
			if (is_reference(held) || (was && is_reference(*was)) || (inline_desc && !base_is_inline)) {
				out.push_back(where);
				return;
			}
			into();
		};
		for (const desc::field_schema& field : schema.fields) {
			std::vector<std::string> pointers{ field.key };
			for (const std::string& alias : field.read_aliases) pointers.push_back(alias);
			for (const std::string& pointer : pointers) {
				const std::string where = at + pointer;
				const json::value* held = desc::json_pointer_get(edited, where);
				if (!held || !held->is_object()) continue;
				if (is_tag_kind(field.kind)) {
					whole_or_into(*held, where, [&] {
						const json::value* type = held->as_object().if_contains("__type");
						const desc::type_schema* nested = type && type->is_string() ? find(std::string_view(type->as_string())) : nullptr;
						if (nested) collect_whole(find, *nested, base, edited, where, out, depth + 1);
					});
				} else if (field.kind == desc::field_kind::structure) {
					if (const desc::type_schema* nested = find(field.ref_type)) collect_whole(find, *nested, base, edited, where, out, depth + 1);
				} else if (field.kind == desc::field_kind::map) {
					const desc::type_schema* nested = field.element == desc::field_kind::structure ? find(field.ref_type) : nullptr;
					for (const auto& entry : held->as_object()) {
						if (!entry.value().is_object()) continue;
						const std::string item = where + "/" + token_of(entry.key());
						if (is_tag_kind(field.element)) whole_or_into(entry.value(), item, [] {});
						else if (nested) collect_whole(find, *nested, base, edited, item, out, depth + 1);
					}
				}
			}
		}
	}
}

namespace
{
	// The written worlds follow the edited ones node by node.
	class record_references
	{
	public:
		using prefab_node = scn::prefab_desc::prefab_node;

		record_references(const desc::desc_system& descs, scn::ecs_assembler& assembler) : m_descs(descs), m_assembler(assembler) {}

		// A world's records may instantiate a prefab its instance nodes instantiate: only its file says so (#993).
		void set_file(const res::tag& file) { m_file = file; }

		void node(const prefab_node& edited, boost::json::object& written)
		{
			if (boost::json::value* records = written.if_contains("overrides"); records && records->is_array()) {
				for (boost::json::value& item : records->as_array()) {
					record(edited, item);
				}
			}
			boost::json::value* children = written.if_contains("children");
			if (!children || !children->is_array() || children->as_array().size() != edited.children.size()) return;
			for (std::size_t i = 0; i < edited.children.size(); ++i) {
				if (boost::json::object* child = children->as_array()[i].if_object()) node(edited.children[i], *child);
			}
		}

	private:
		static std::string type_of(const scn::prefab_desc::prefab_comp_node& component)
		{
			if (!component.type_name.empty()) return component.type_name;
			if (!component.parent_desc.is_valid()) return {};
			component.parent_desc.wait();
			return component.parent_desc.is_ready() ? std::string(component.parent_desc->get_type()) : std::string{};
		}

		const std::optional<prefab_node>& base_of(const prefab_node& owner, const std::vector<std::uint64_t>& target)
		{
			auto key = std::make_pair(&owner, target);
			auto found = m_bases.find(key);
			if (found == m_bases.end()) {
				found = m_bases.emplace(std::move(key), edt::override_edit::find_base_node(m_assembler, owner, target, m_file)).first;
			}
			return found->second;
		}

		void record(const prefab_node& owner, boost::json::value& written)
		{
			const auto parsed = scn::parse_override_record(written);
			boost::json::value* value = written.is_object() ? written.as_object().if_contains("value") : nullptr;
			if (!parsed || !value || parsed->op != scn::override_op::set || parsed->component.empty()
				|| parsed->component == scn::transform_pseudo_component) {
				return;
			}
			const std::optional<prefab_node>& base = base_of(owner, parsed->target);
			if (!base) return;
			const auto component = base->components.find(parsed->component);
			if (component == base->components.end()) return;
			const std::string type = type_of(component->second);
			if (type.empty()) {
				egLOG_WARN("Editor/Save", "override record of component '{}' at '{}': the component's desc did not load, its references are written as they are",
					parsed->component, parsed->path);
				return;
			}
			if (parsed->type_version == 0) {
				// Only what loading would stamp: a type no layer knows, or a field the type no longer has, stays without a
				// version, or its steps would run on it again later.
				scn::override_record stamped = *parsed;
				const scn::record_migration outcome = scn::migrate_override_record(m_descs, type, stamped).outcome;
				if (outcome == scn::record_migration::kept && stamped.type_version > 0) {
					written.as_object()["version"] = stamped.type_version;
					// The insert may have moved the members.
					value = written.as_object().if_contains("value");
				}
			}
			const desc::type_schema* schema = m_descs.find_schema(type);
			if (!schema) return;
			if (!parsed->path.empty()) {
				m_descs.write_references(*schema, parsed->path, *value);
				return;
			}
			// A record of the whole component is merged into it.
			const boost::json::value merged_into(edt::override_edit::component_json(component->second));
			m_descs.write_references(*schema, {}, *value, &merged_into);
		}

		const desc::desc_system& m_descs;
		scn::ecs_assembler& m_assembler;
		res::tag m_file;
		std::map<std::pair<const prefab_node*, std::vector<std::uint64_t>>, std::optional<prefab_node>> m_bases;
	};

}

void edt::override_edit::write_record_references(const desc::desc_system& descs, scn::ecs_assembler& assembler,
	const std::vector<scn::world_desc>& worlds, std::span<const res::tag> files, json::value& level_file)
{
	json::value* written = level_file.is_object() ? level_file.as_object().if_contains("worlds") : nullptr;
	// A level saved over its parent may leave the worlds out.
	if (!written || !written->is_array() || written->as_array().size() != worlds.size()) return;
	record_references records(descs, assembler);
	for (std::size_t i = 0; i < worlds.size(); ++i) {
		records.set_file(i < files.size() ? files[i] : res::tag{});
		if (json::object* world = written->as_array()[i].if_object()) records.node(worlds[i].get_root(), *world);
	}
}

std::vector<std::string> edt::override_edit::whole_values(const desc::desc_system& descs, const desc::type_schema& schema,
	const json::value& base, const json::value& edited)
{
	std::vector<std::string> out;
	collect_whole([&descs](std::string_view name) { return descs.find_schema(name); }, schema, base, edited, {}, out, 0);
	return out;
}

void edt::override_edit::merge_layer(const desc::schema_registry& schemas, const desc::type_schema& schema, json::object& into,
	const json::object& layer)
{
	std::vector<std::string> whole;
	collect_whole([&schemas](std::string_view name) { return schemas.find(name); }, schema, json::value(into), json::value(layer), {}, whole, 0);
	desc::json_deep_merge(into, layer);
	if (whole.empty()) return;
	json::value merged(std::move(into));
	const json::value given(layer);
	for (const std::string& pointer : whole) {
		if (const json::value* value = desc::json_pointer_get(given, pointer)) desc::json_pointer_set(merged, pointer, *value);
	}
	into = std::move(merged.as_object());
}

namespace
{
	// `prefix`: what the outer levels of `patch` spell of a key of `schema` (a patch nests "/transform/position" as objects);
	// `at`: the pointer of `schema`'s object in the component.
	std::string binary_ref_in(const desc::schema_registry& schemas, const desc::type_schema& schema, const json::object& patch,
		const std::string& prefix, const std::string& at, int depth)
	{
		if (depth >= k_max_depth) return {};
		for (const auto& member : patch) {
			const std::string local = prefix + "/" + token_of(member.key());
			if (const desc::field_schema* field = schema.find_field(local)) {
				if (field->kind == desc::field_kind::binary_ref) return at + local;
				if (field->kind != desc::field_kind::structure || !member.value().is_object()) continue;
				if (const desc::type_schema* nested = schemas.find(field->ref_type)) {
					if (std::string found = binary_ref_in(schemas, *nested, member.value().as_object(), {}, at + local, depth + 1); !found.empty()) {
						return found;
					}
				}
				continue;
			}
			if (member.value().is_object()) {
				if (std::string found = binary_ref_in(schemas, schema, member.value().as_object(), local, at, depth + 1); !found.empty()) {
					return found;
				}
			}
		}
		return {};
	}
}

std::string edt::override_edit::binary_ref_in_patch(const desc::schema_registry& schemas, const desc::type_schema& schema,
	const json::object& patch)
{
	return binary_ref_in(schemas, schema, patch, {}, {}, 0);
}

const scn::prefab_desc* edt::override_edit::referenced_prefab(const prefab_node& node)
{
	for (const auto& [key, comp] : node.components) {
		if (!comp.parent_desc.is_valid() || !comp.parent_desc.is_ready()) continue;
		if (comp.parent_desc->get_type() != scn::prefab_desc::__type) continue;
		auto ptr = comp.parent_desc.get();
		if (ptr) return static_cast<const scn::prefab_desc*>(ptr.get());
	}
	return nullptr;
}

namespace
{
	std::optional<edt::override_edit::missing_prefab> unloaded_reference(const edt::override_edit::prefab_node& node)
	{
		for (const auto& [key, comp] : node.components) {
			const bool may_be_prefab = comp.type_name.empty() || comp.type_name == "prefab_desc" || comp.type_name == "world_desc";
			// A refused reference (a prefab that instantiates itself) names no file: no load failed, the path leads nowhere.
			if (!may_be_prefab || !comp.parent_desc.is_valid() || !comp.parent_desc.get_tag().is_valid()) continue;
			const bool failed = comp.parent_desc.has_error();
			if (failed || !comp.parent_desc.is_ready()) {
				return edt::override_edit::missing_prefab{ std::string(comp.parent_desc.get_tag().view()), !failed };
			}
		}
		return std::nullopt;
	}

	// The nodes on the way to a target, each expanded the way reconcile does it: records of intermediate prefabs
	// land in the nodes below them. Heap-owned, so the pointers survive moving this around.
	struct composed_path
	{
		std::unique_ptr<prefab_node> copy;
		std::vector<std::unique_ptr<prefab_node>> expansions;
		const prefab_node* raw = nullptr;      // the node as it is stored (inside copy or an expansion)
		const prefab_node* composed = nullptr; // the same node expanded
	};

	const prefab_node* expand_node(scn::ecs_assembler& assembler, const prefab_node& raw, std::vector<std::unique_ptr<prefab_node>>& keep,
		const res::tag& file = {})
	{
		auto expanded = std::make_unique<prefab_node>();
		res::tag source;
		if (!scn::expand_instance(assembler, raw, *expanded, source, file)) return &raw;
		keep.push_back(std::move(expanded));
		return keep.back().get();
	}

	// `without_target_edits`: leave out the owner's own set records of the target node, the edit a base is for.
	// `file` is the owner's only: what lies below it is content of prefabs, expanded without a file for now (#995).
	std::optional<composed_path> compose_path(scn::ecs_assembler& assembler, const prefab_node& owner, std::span<const uint64_t> target,
		const res::tag& file, bool without_target_edits)
	{
		composed_path path;
		path.copy = std::make_unique<prefab_node>(owner);
		if (without_target_edits) {
			std::erase_if(path.copy->overrides, [&] (const scn::override_record& r) {
				return r.op == scn::override_op::set && std::ranges::equal(r.target, target);
			});
		}
		path.raw = path.copy.get();
		path.composed = expand_node(assembler, *path.raw, path.expansions, file);
		for (uint64_t id : target) {
			auto child = std::ranges::find(path.composed->children, id, &prefab_node::node_id);
			if (child == path.composed->children.end()) return std::nullopt;
			path.raw = &*child;
			path.composed = expand_node(assembler, *path.raw, path.expansions);
		}
		return path;
	}
}

std::optional<edt::override_edit::missing_prefab> edt::override_edit::missing_prefab_on(
	scn::ecs_assembler& assembler, const prefab_node& owner, std::span<const uint64_t> target, const res::tag& file)
{
	std::vector<std::unique_ptr<prefab_node>> keep;
	const prefab_node* raw = &owner;
	for (const uint64_t id : target) {
		// Asked before expanding: expand_instance would wait for a prefab that is still loading.
		if (!referenced_prefab(*raw)) {
			if (std::optional<missing_prefab> missing = unloaded_reference(*raw)) return missing;
		}
		const prefab_node* composed = expand_node(assembler, *raw, keep, raw == &owner ? file : res::tag{});
		const auto child = std::ranges::find(composed->children, id, &prefab_node::node_id);
		if (child == composed->children.end()) return std::nullopt;
		raw = &*child;
	}
	return std::nullopt;
}

std::vector<edt::override_edit::listed_node> edt::override_edit::list_children(
	scn::ecs_assembler& assembler, const prefab_node& owner, std::span<const uint64_t> target, const res::tag& file, std::size_t limit,
	std::size_t* total)
{
	std::vector<listed_node> out;
	if (total) *total = 0;
	auto path = compose_path(assembler, owner, target, file, false);
	if (!path) return out;

	if (total) *total = path->composed->children.size();
	std::vector<std::unique_ptr<prefab_node>> keep;
	out.reserve(std::min(path->composed->children.size(), limit));
	for (const auto& child : path->composed->children) {
		if (out.size() >= limit) break;
		const prefab_node* expanded = expand_node(assembler, child, keep);
		listed_node listed;
		listed.node.name = child.name;
		listed.node.node_id = child.node_id;
		listed.node.components = expanded->components;
		listed.has_children = !expanded->children.empty();
		out.push_back(std::move(listed));
	}
	return out;
}

std::optional<edt::override_edit::prefab_node> edt::override_edit::find_base_node(
	scn::ecs_assembler& assembler, const prefab_node& owner, std::span<const uint64_t> target, const res::tag& file)
{
	auto path = compose_path(assembler, owner, target, file, true);
	if (!path) return std::nullopt;
	const prefab_node* raw = path->raw;
	const prefab_node* composed = path->composed;

	// An instance node's own transform places it when it spells one out, otherwise the prefab root's does.
	const prefab_node& placed = raw->has_transform ? *raw : *composed;
	prefab_node base;
	base.name = raw->name;
	base.node_id = raw->node_id;
	base.position = placed.position;
	base.rotation = placed.rotation;
	base.scale = placed.scale;
	base.has_transform = true;
	base.components = composed->components;
	return base;
}

edt::override_edit::view_source edt::override_edit::level_view_source(const scene_document& scene)
{
	return { [&scene] { return scene.active_world_idx; }, [&scene] { return static_cast<uint64_t>(scene.desc_generation); }, [&scene] { return scene.active_world_tag(); } };
}

edt::override_edit::view_source edt::override_edit::prefab_view_source(const prefab_document& prefab)
{
	// Worlds are 0.., so a document's key is below them; its working copy is replaced by undo/revert (working_replaced) and edited in place (generation).
	return { [&prefab] { return -1 - static_cast<int>(prefab.id()); }, [&prefab] { return prefab.generation() + prefab.working_replaced(); }, [&prefab] { return prefab.source(); } };
}

void edt::override_edit::view_cache::invalidate()
{
	m_bases.clear();
	m_children.clear();
	m_stale.clear();
}

res::tag edt::override_edit::view_cache::active_file() const
{
	return m_source.file();
}

void edt::override_edit::view_cache::sync_generation()
{
	const uint64_t generation = m_source.generation();
	if (m_generation == generation) return;
	invalidate();
	m_generation = generation;
}

std::shared_ptr<const void> edt::override_edit::view_cache::source_of(const prefab_node& owner) const
{
	const scn::prefab_desc* prefab = referenced_prefab(owner);
	res::resource_system* resources = m_services.resources();
	if (!prefab || !resources) return {};
	return resources->require<scn::prefab_desc>(prefab->get_tag()).get_control_block();
}

template<typename T>
const edt::override_edit::view_cache::entry<T>* edt::override_edit::view_cache::find_entry(std::vector<entry<T>>& entries, int world,
	uint64_t owner_id, std::span<const uint64_t> target, const std::weak_ptr<const void>& source)
{
	for (auto it = entries.begin(); it != entries.end(); ++it) {
		if (it->world != world || it->owner_id != owner_id || !std::ranges::equal(it->target, target)) continue;
		if (!it->source.owner_before(source) && !source.owner_before(it->source)) return &*it;
		entries.erase(it);
		break;
	}
	return nullptr;
}

std::shared_ptr<const std::optional<edt::override_edit::prefab_node>> edt::override_edit::view_cache::base(
	const prefab_node& owner, std::span<const uint64_t> target)
{
	sync_generation();
	const std::weak_ptr<const void> source = source_of(owner);
	if (const auto* found = find_entry(m_bases, m_source.key(), owner.node_id, target, source)) return found->value;
	auto value = std::make_shared<const std::optional<prefab_node>>(find_base_node(*m_services.assembler(), owner, target, active_file()));
	m_bases.push_back({ m_source.key(), owner.node_id, std::vector<uint64_t>(target.begin(), target.end()), value, source });
	return value;
}

std::shared_ptr<const std::vector<edt::override_edit::listed_node>> edt::override_edit::view_cache::children(
	const prefab_node& owner, std::span<const uint64_t> target)
{
	sync_generation();
	const std::weak_ptr<const void> source = source_of(owner);
	if (const auto* found = find_entry(m_children, m_source.key(), owner.node_id, target, source)) return found->value;
	auto value = std::make_shared<const std::vector<listed_node>>(list_children(*m_services.assembler(), owner, target, active_file()));
	m_children.push_back({ m_source.key(), owner.node_id, std::vector<uint64_t>(target.begin(), target.end()), value, source });
	return value;
}

std::shared_ptr<const std::vector<edt::override_edit::stale_record>> edt::override_edit::view_cache::stale(const prefab_node& owner)
{
	sync_generation();
	const std::weak_ptr<const void> source = source_of(owner);
	if (const auto* found = find_entry(m_stale, m_source.key(), owner.node_id, {}, source)) return found->value;
	std::vector<stale_record> found;
	if (!referenced_prefab(owner)) {
		auto none = std::make_shared<const std::vector<stale_record>>();
		m_stale.push_back({ m_source.key(), owner.node_id, {}, none, source });
		return none;
	}
	for (const scn::stale_override& entry : scn::find_stale_records(*m_services.assembler(), owner)) {
		const bool keep = entry.why == scn::stale_override::reason::duplicated_by_migration || entry.why == scn::stale_override::reason::not_migrated;
		found.push_back({ entry.index, entry.what, keep });
	}
	auto value = std::make_shared<const std::vector<stale_record>>(std::move(found));
	m_stale.push_back({ m_source.key(), owner.node_id, {}, value, source });
	return value;
}

json::object edt::override_edit::component_json(const scn::prefab_desc::prefab_comp_node& comp)
{
	if (comp.parent_desc.is_valid() && comp.parent_desc.is_ready()) {
		auto parent = comp.parent_desc.get();
		return scn::compose_component_json(comp, parent.get());
	}
	return scn::compose_component_json(comp, nullptr);
}

json::object edt::override_edit::diff(const json::object& base, const json::object& edited)
{
	json::object out;
	for (const auto& member : edited) {
		if (member.key().starts_with("__")) continue;
		const auto* before = base.if_contains(member.key());
		if (before && before->is_object() && member.value().is_object()) {
			json::object nested = diff(before->as_object(), member.value().as_object());
			if (!nested.empty()) out.insert_or_assign(member.key(), std::move(nested));
		} else if (!before || !same_value(*before, member.value())) {
			out.insert_or_assign(member.key(), member.value());
		}
	}
	return out;
}

json::object edt::override_edit::effective_component(
	const prefab_node& owner, std::span<const uint64_t> target, const std::string& component, json::object base)
{
	json::value holder = std::move(base);
	for (const auto& record : owner.overrides) {
		if (record.op != scn::override_op::set || !same_target(record, target, component)) continue;
		if (record.path.empty()) {
			if (record.value.is_object()) desc::json_deep_merge(holder.as_object(), record.value.as_object());
		} else {
			desc::json_pointer_set(holder, record.path, record.value);
		}
	}
	return std::move(holder.as_object());
}

void edt::override_edit::effective_transform(
	const prefab_node& owner, std::span<const uint64_t> target, const prefab_node& base,
	glm::vec3& position, glm::vec3& rotation, glm::vec3& scale)
{
	json::value holder = json::object{
		{ "position", json::value_from(base.position) },
		{ "rotation", json::value_from(base.rotation) },
		{ "scale", json::value_from(base.scale) },
	};
	for (const auto& record : owner.overrides) {
		if (record.op != scn::override_op::set || !same_target(record, target, std::string{ scn::transform_pseudo_component })) continue;
		if (record.path.empty()) {
			if (record.value.is_object()) desc::json_deep_merge(holder.as_object(), record.value.as_object());
		} else {
			desc::json_pointer_set(holder, record.path, record.value);
		}
	}
	try {
		const auto& t = holder.as_object();
		position = json::value_to<glm::vec3>(t.at("position"));
		rotation = json::value_to<glm::vec3>(t.at("rotation"));
		scale = json::value_to<glm::vec3>(t.at("scale"));
	} catch (const std::exception&) {
		position = base.position;
		rotation = base.rotation;
		scale = base.scale;
	}
}

void edt::override_edit::write_component(
	prefab_node& owner, std::span<const uint64_t> target, const std::string& component,
	const json::object& base, const json::object& edited, const desc::desc_system* descs, const desc::type_schema* schema)
{
	json::value changed = diff(base, edited);
	erase_records(owner, target, component);

	std::vector<scn::override_record> whole;
	// The records follow the type as it is now (#1255).
	const int version = descs && schema ? descs->current_version(schema->name) : 0;
	const json::value base_value(base);
	const json::value edited_value(edited);
	const std::vector<std::string> replaced = descs && schema ? whole_values(*descs, *schema, base_value, edited_value) : std::vector<std::string>{};
	for (const std::string& pointer : replaced) {
		const json::value* now = desc::json_pointer_get(edited_value, pointer);
		if (!now) continue;
		desc::json_pointer_remove(changed, pointer);
		// The objects the removal left empty on the way say nothing.
		for (std::string parent = pointer.substr(0, pointer.rfind('/')); !parent.empty(); parent = parent.substr(0, parent.rfind('/'))) {
			const json::value* left = desc::json_pointer_get(changed, parent);
			if (!left || !left->is_object() || !left->as_object().empty()) break;
			desc::json_pointer_remove(changed, parent);
		}
		const json::value* was = desc::json_pointer_get(base_value, pointer);
		if (was && same_value(*was, *now)) continue;
		scn::override_record record;
		record.target.assign(target.begin(), target.end());
		record.component = component;
		record.path = pointer;
		record.value = *now;
		record.type_version = version;
		whole.push_back(std::move(record));
	}

	if (!changed.as_object().empty()) {
		scn::override_record record;
		record.target.assign(target.begin(), target.end());
		record.component = component;
		record.value = std::move(changed);
		record.type_version = version;
		owner.overrides.push_back(std::move(record));
	}
	// After the record of the whole component: applied later, each sets its value over what that one merged.
	for (scn::override_record& record : whole) owner.overrides.push_back(std::move(record));
}

void edt::override_edit::remove_whole_value(prefab_node& owner, std::span<const uint64_t> target, const std::string& component, const std::string& pointer)
{
	ASSERT_MSG(!pointer.empty() && pointer.front() == '/', "remove_whole_value: the pointer of a field starts with '/'");
	const std::string below = pointer + "/";
	std::erase_if(owner.overrides, [&] (const scn::override_record& r) {
		return same_target(r, target, component) && !r.path.empty() && (r.path == pointer || r.path.starts_with(below));
	});
}

void edt::override_edit::set_whole_value(prefab_node& owner, std::span<const uint64_t> target, const std::string& component, const std::string& pointer,
	json::value value, int version)
{
	ASSERT_MSG(!pointer.empty() && pointer.front() == '/', "set_whole_value: the pointer of a field starts with '/' (an empty one is the whole component: write_component)");
	remove_whole_value(owner, target, component, pointer);
	scn::override_record record;
	record.target.assign(target.begin(), target.end());
	record.component = component;
	record.path = pointer;
	record.value = std::move(value);
	record.type_version = version;
	owner.overrides.push_back(std::move(record));
}

const json::value* edt::override_edit::whole_value(const prefab_node& owner, std::span<const uint64_t> target, const std::string& component, const std::string& pointer)
{
	for (auto at = owner.overrides.rbegin(); at != owner.overrides.rend(); ++at) {
		if (same_target(*at, target, component) && at->path == pointer) return &at->value;
	}
	return nullptr;
}

void edt::override_edit::write_transform(
	prefab_node& owner, std::span<const uint64_t> target, const prefab_node& base,
	glm::vec3 position, glm::vec3 rotation, glm::vec3 scale)
{
	const std::string component{ scn::transform_pseudo_component };
	json::object changed;
	if (!edt::same_position(position, base.position)) changed["position"] = json::value_from(position);
	if (glm::any(glm::equal(scale, glm::vec3{ 0.f }))) {
		// The rotation given for a flat node was read from a matrix that holds none: what the records say stays.
		for (const scn::override_record& record : owner.overrides) {
			if (!same_target(record, target, component) || !record.value.is_object()) continue;
			if (const json::value* kept = record.value.as_object().if_contains("rotation")) changed["rotation"] = *kept;
		}
	} else if (!same_rotation(rotation, base.rotation)) {
		changed["rotation"] = json::value_from(rotation);
	}
	if (!edt::same_scale(scale, base.scale)) changed["scale"] = json::value_from(scale);

	erase_records(owner, target, component);
	if (changed.empty()) return;

	scn::override_record record;
	record.target.assign(target.begin(), target.end());
	record.component = component;
	record.value = std::move(changed);
	owner.overrides.push_back(std::move(record));
}

bool edt::override_edit::has_record(const prefab_node& owner, std::span<const uint64_t> target, const std::string& component)
{
	return std::ranges::any_of(owner.overrides, [&] (const scn::override_record& r) { return same_target(r, target, component); });
}

bool edt::override_edit::reset(prefab_node& owner, std::span<const uint64_t> target, const std::string& component)
{
	const bool had = has_record(owner, target, component);
	erase_records(owner, target, component);
	return had;
}

namespace
{
	bool is_vec3(const json::value* value)
	{
		if (!value || !value->is_array() || value->as_array().size() != 3) return false;
		return std::ranges::all_of(value->as_array(), [] (const json::value& number) { return number.is_number(); });
	}

	std::string write_transform_record(prefab_node& node, const scn::override_record& record)
	{
		json::value transform = json::object{
			{ "position", json::value_from(node.position) },
			{ "rotation", json::value_from(node.rotation) },
			{ "scale", json::value_from(node.scale) },
		};
		if (record.path.empty()) {
			if (!record.value.is_object()) return "the transform record needs an object value";
			desc::json_deep_merge(transform.as_object(), record.value.as_object());
		} else if (!desc::json_pointer_set(transform, record.path, record.value)) {
			return std::format("the transform has no '{}'", record.path);
		}
		const auto& fields = transform.as_object();
		if (!is_vec3(fields.if_contains("position")) || !is_vec3(fields.if_contains("rotation")) || !is_vec3(fields.if_contains("scale"))) {
			return "the transform record does not leave three numbers per field";
		}
		node.position = json::value_to<glm::vec3>(fields.at("position"));
		node.rotation = json::value_to<glm::vec3>(fields.at("rotation"));
		node.scale = json::value_to<glm::vec3>(fields.at("scale"));
		node.has_transform = true;
		return {};
	}

	std::string write_component_record(prefab_node& node, const scn::override_record& record)
	{
		scn::prefab_desc::prefab_comp_node& comp = node.components.at(record.component);
		if (record.path.empty()) {
			if (!record.value.is_object()) return std::format("component '{}' can only be merged with an object", record.component);
			desc::json_deep_merge(comp.overrides, record.value.as_object());
			return {};
		}
		json::value held{ std::move(comp.overrides) };
		const bool written = desc::json_pointer_set(held, record.path, record.value);
		comp.overrides = std::move(held.as_object());
		return written ? std::string{} : std::format("component '{}' has no field '{}'", record.component, record.path);
	}
}

namespace
{
	// Whether `later` puts fields under something `held` sets to null or a plain value: merged into one, that would be lost.
	bool builds_on_a_plain_value(const json::object& held, const json::object& later)
	{
		return std::ranges::any_of(later, [&held] (const auto& member) {
			const json::value* before = held.if_contains(member.key());
			if (!before || !member.value().is_object()) return false;
			return !before->is_object() || builds_on_a_plain_value(before->as_object(), member.value().as_object());
		});
	}

	// Whether `held` points into a list that `merge` puts an object in place of.
	bool points_into_a_list_replaced_by(const scn::override_record& held, const json::object& merge)
	{
		std::vector<std::string> tokens;
		if (!desc::json_pointer_tokens(held.path, tokens)) return false;
		const json::object* at = &merge;
		for (std::size_t i = 0; i < tokens.size(); ++i) {
			const json::value* said = at->if_contains(tokens[i]);
			if (!said) return i > 0 && (tokens[i] == "-" || std::ranges::all_of(tokens[i], [] (char c) { return c >= '0' && c <= '9'; }));
			if (!said->is_object()) return false;
			at = &said->as_object();
		}
		return false;
	}

	// Merges into `held`, a record at a pointer, what a later merge of the whole component says of its place. False: nothing of
	// the record is left, the merge sets that place itself.
	bool take_from_merge(scn::override_record& held, const json::object& merge)
	{
		std::vector<std::string> tokens;
		if (!desc::json_pointer_tokens(held.path, tokens)) return true;
		const json::object* at = &merge;
		const json::value* said = nullptr;
		for (std::size_t i = 0; i < tokens.size(); ++i) {
			said = at->if_contains(tokens[i]);
			if (!said) return true;
			if (i + 1 == tokens.size()) break;
			if (!said->is_object()) return false;
			at = &said->as_object();
		}
		if (!said->is_object()) return false;
		if (held.value.is_object()) desc::json_deep_merge(held.value.as_object(), said->as_object());
		else held.value = *said;
		return true;
	}

	// Adds a change made now, after all that is there, without piling up records: a second change of a field replaces the first, a
	// merge of some fields of a component joins the merge before it (#2021).
	void put_record(std::vector<scn::override_record>& records, scn::override_record record)
	{
		const auto same_place = [&record] (const scn::override_record& held) {
			return held.op == record.op && held.component == record.component && held.target == record.target;
		};
		// Up to the last record of another kind (it may take away what is before it) or of another version of the type, which may
		// call the fields otherwise, the records stay as they are.
		const auto fixed = std::ranges::find_if(records.rbegin(), records.rend(), [&] (const scn::override_record& held) {
			return held.op != scn::override_op::set || (same_place(held) && held.type_version != record.type_version);
		});
		const auto open = fixed.base();
		if (!record.path.empty() || !record.value.is_object()) {
			const std::string below = record.path + "/";
			records.erase(std::remove_if(open, records.end(), [&] (const scn::override_record& held) {
				return same_place(held) && (record.path.empty() || held.path == record.path || held.path.starts_with(below));
			}), records.end());
			records.push_back(std::move(record));
			return;
		}
		const auto merges_before = std::ranges::find_if(records.rbegin(), std::make_reverse_iterator(open), [&] (const scn::override_record& held) {
			return same_place(held) && held.path.empty();
		});
		if (merges_before == std::make_reverse_iterator(open) || !merges_before->value.is_object()
			|| builds_on_a_plain_value(merges_before->value.as_object(), record.value.as_object())
			|| std::any_of(open, records.end(), [&] (const scn::override_record& held) {
				return same_place(held) && points_into_a_list_replaced_by(held, record.value.as_object());
			})) {
			records.push_back(std::move(record));
			return;
		}
		desc::json_deep_merge(merges_before->value.as_object(), record.value.as_object());
		for (auto held = open; held != records.end();) {
			const bool replaced = same_place(*held) && !held->path.empty() && !take_from_merge(*held, record.value.as_object());
			held = replaced ? records.erase(held) : std::next(held);
		}
	}

	// A node that instantiates a prefab, also while the handle of that prefab is still loading: then the type name of the component tells.
	bool instantiates_prefab(const prefab_node& node)
	{
		if (edt::override_edit::referenced_prefab(node)) return true;
		return std::ranges::any_of(node.components, [] (const auto& entry) {
			const auto& comp = entry.second;
			return comp.parent_desc.is_valid() && !comp.parent_desc.is_ready() && comp.type_name == scn::prefab_desc::__type;
		});
	}
}

std::string edt::override_edit::fold_record(scn::prefab_desc& prefab, const scn::override_record& record)
{
	if (record.op != scn::override_op::set) {
		return "only a changed value can be moved into a prefab, not a removed or added node or component";
	}
	scn::prefab_desc working = prefab;
	prefab_node* node = &working.get_root();
	for (std::size_t depth = 0; depth < record.target.size(); ++depth) {
		const auto child = std::ranges::find(node->children, record.target[depth], &prefab_node::node_id);
		if (child != node->children.end()) {
			node = &*child;
			continue;
		}
		if (!instantiates_prefab(*node)) {
			return std::format("node '{}' of the prefab has no child with that id any more", node->name);
		}
		scn::override_record forwarded = record;
		forwarded.target.erase(forwarded.target.begin(), forwarded.target.begin() + static_cast<std::ptrdiff_t>(depth));
		put_record(node->overrides, std::move(forwarded));
		prefab = std::move(working);
		return {};
	}

	std::string error;
	if (record.component == scn::transform_pseudo_component && (node->has_transform || !instantiates_prefab(*node))) {
		error = write_transform_record(*node, record);
	} else if (node->components.contains(record.component)) {
		error = write_component_record(*node, record);
	} else if (instantiates_prefab(*node)) {
		scn::override_record forwarded = record;
		forwarded.target.clear();
		put_record(node->overrides, std::move(forwarded));
	} else {
		error = std::format("the prefab has no component '{}' on node '{}'", record.component, node->name);
	}
	if (error.empty()) prefab = std::move(working);
	return error;
}

namespace
{
	std::size_t count_in(const prefab_node& node, const res::tag& tag)
	{
		const scn::prefab_desc* prefab = edt::override_edit::referenced_prefab(node);
		std::size_t count = prefab && prefab->get_tag() == tag ? 1 : 0;
		for (const prefab_node& child : node.children) count += count_in(child, tag);
		return count;
	}
}

std::size_t edt::override_edit::count_instances(const std::vector<scn::world_desc>& worlds, const res::tag& tag)
{
	std::size_t total = 0;
	for (const scn::world_desc& world : worlds) total += count_in(world.get_root(), tag);
	return total;
}

namespace
{
	void migrate_below(const scn::ecs_assembler& assembler, prefab_node& node, std::size_t& changed, std::size_t& moved)
	{
		// A document just read may still be loading the prefabs its nodes instantiate.
		for (const auto& entry : node.components) {
			const auto& comp = entry.second;
			if (comp.type_name.empty() || comp.type_name == scn::prefab_desc::__type) comp.parent_desc.wait();
		}
		if (edt::override_edit::referenced_prefab(node) && !node.overrides.empty()) {
			const std::vector<scn::override_record> before = node.overrides;
			changed += scn::migrate_records(assembler, node);
			for (std::size_t i = 0; i < before.size() && i < node.overrides.size(); ++i) {
				if (before[i].path != node.overrides[i].path || before[i].value != node.overrides[i].value) ++moved;
			}
		}
		for (prefab_node& child : node.children) migrate_below(assembler, child, changed, moved);
	}
}

std::size_t edt::override_edit::migrate_instance_records(const scn::ecs_assembler& assembler, prefab_node& root, std::size_t* moved)
{
	std::size_t changed = 0;
	std::size_t moved_here = 0;
	migrate_below(assembler, root, changed, moved_here);
	if (moved) *moved = moved_here;
	return changed;
}
