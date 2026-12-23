#include "edt_prefab_from_node.h"
#include "edt_override_edit.h"
#include <snk/desc/desc_json_ops.h>
#include <snk/desc/desc_node_id.h>
#include <snk/desc/desc_schema.h>
#include <snk/desc/desc_system.h>
#include <snk/resource/res_system.h>
#include <snk/scene/level/scn_world_display_desc.h>
#include <snk/scene/scn_ecs_assembler.h>
#include <snk/scene/scn_screen_anchor_desc.h>
#include <boost/json.hpp>
#include <algorithm>
#include <format>
#include <memory>
#include <optional>
#include <string_view>
#include <unordered_set>

namespace json = boost::json;

namespace
{
	using prefab_node = edt::prefab_from_node::prefab_node;
	using component = scn::prefab_desc::prefab_comp_node;

	constexpr std::string_view k_memory = "memory://";
	constexpr std::string_view k_world_type = "world_desc";
	constexpr int k_max_depth = 32;

	bool is_memory_file(std::string_view tag)
	{
		// An inline desc has a tag there too, and is written inline.
		return tag.starts_with(k_memory) && !desc::is_override_tag(tag);
	}

	bool is_instance(const prefab_node& node)
	{
		return std::ranges::any_of(node.components, [](const auto& entry) {
			const component& held = entry.second;
			if (held.type_name == scn::prefab_desc::__type) return true;
			return held.parent_desc.is_ready() && held.parent_desc->get_type() == scn::prefab_desc::__type;
		});
	}

	// The first string of `value` that names a memory:// file, wherever it is.
	std::optional<std::string> memory_tag_in(const json::value& value, int depth = 0)
	{
		if (depth > k_max_depth) return std::nullopt;
		if (const json::string* text = value.if_string()) {
			return is_memory_file(*text) ? std::optional{ std::string(*text) } : std::nullopt;
		}
		if (const json::array* items = value.if_array()) {
			for (const json::value& item : *items) {
				if (auto found = memory_tag_in(item, depth + 1)) return found;
			}
		}
		if (const json::object* fields = value.if_object()) {
			for (const auto& field : *fields) {
				if (auto found = memory_tag_in(field.value(), depth + 1)) return found;
			}
		}
		return std::nullopt;
	}

	// What the file would hold of a memory:// file: the node's own content, not that of the prefabs it instantiates.
	std::string memory_refusal(const prefab_node& node)
	{
		for (const auto& [key, held] : node.components) {
			std::optional<std::string> memory = memory_tag_in(json::value(held.overrides));
			if (held.parent_desc.is_valid() && is_memory_file(held.parent_desc.get_tag().view())) {
				memory = std::string(held.parent_desc.get_tag().view());
			}
			if (memory) {
				return std::format("the component '{}' of '{}' refers to {}, which is no file of the project",
					key, node.name, *memory);
			}
		}
		for (const scn::override_record& record : node.overrides) {
			if (const auto memory = memory_tag_in(record.value)) {
				return std::format("an override of '{}' refers to {}, which is no file of the project", node.name, *memory);
			}
		}
		for (const prefab_node& child : node.children) {
			if (std::string why = memory_refusal(child); !why.empty()) return why;
		}
		return {};
	}

	// How many prefabs an instance opens one inside another: the root of its prefab may be an instance too.
	std::size_t prefabs_opened(const prefab_node& node, std::size_t limit)
	{
		std::size_t opened = 0;
		const scn::prefab_desc* prefab = edt::override_edit::referenced_prefab(node);
		while (prefab && opened <= limit) {
			++opened;
			prefab = edt::override_edit::referenced_prefab(prefab->get_root());
		}
		return opened;
	}

	class expander
	{
	public:
		expander(const scn::ecs_assembler& assembler, std::size_t nesting_limit) : m_assembler(assembler), m_limit(nesting_limit) {}

		// `node` with every instance and record below it replaced by what a spawn builds. False: too deep or too many nodes.
		bool expand(const prefab_node& node, prefab_node& out, std::size_t nesting = 0)
		{
			if (++m_nodes > scn::spawn_limits{}.nodes_per_spawn) return false;
			res::tag source;
			if (!scn::expand_instance(m_assembler, node, out, source)) out = node;
			nesting += prefabs_opened(node, m_limit);
			if (nesting > m_limit) return false;
			for (prefab_node& child : out.children) {
				prefab_node whole;
				if (!expand(child, whole, nesting)) return false;
				child = std::move(whole);
			}
			return true;
		}

	private:
		const scn::ecs_assembler& m_assembler;
		std::size_t m_limit;
		std::size_t m_nodes = 0;
	};

	void collect_ids(const prefab_node& node, std::unordered_set<std::uint64_t>& ids)
	{
		ids.insert(node.node_id);
		for (const prefab_node& child : node.children) collect_ids(child, ids);
	}

	// A schema of a C++ type has pointers ("/target") as keys, one of a file plain names.
	const json::value* field_value(const json::value& values, std::string_view key)
	{
		if (key.starts_with('/')) return desc::json_pointer_get(values, key);
		return values.is_object() ? values.as_object().if_contains(key) : nullptr;
	}

	std::string shown_key(std::string_view key)
	{
		return std::string(key.starts_with('/') ? key.substr(1) : key);
	}

	// The references of the components of an expanded tree (see refusal).
	class reference_check
	{
	public:
		reference_check(const scn::ecs_assembler& assembler, const prefab_node& tree)
			: m_assembler(assembler), m_descs(assembler.get_desc_system())
		{
			collect_ids(tree, m_inside);
		}

		std::string check(const prefab_node& node) const
		{
			for (const auto& [key, held] : node.components) {
				if (std::string why = check_component(held); !why.empty()) {
					return std::format("the component '{}' of '{}' {}", key, node.name, why);
				}
			}
			for (const prefab_node& child : node.children) {
				if (std::string why = check(child); !why.empty()) return why;
			}
			return {};
		}

	private:
		static std::string by_path(std::string_view field, const json::value& path, std::string_view world)
		{
			return std::format("names a node by its path from the root of {}, which another instance of the prefab would share: {} = {}",
				world.empty() ? std::string{ "the world" } : std::format("the world '{}'", world), field, json::serialize(path));
		}

		static const json::array* path_of(const json::value* value)
		{
			const json::array* path = value ? value->if_array() : nullptr;
			return path && !path->empty() ? path : nullptr;
		}

		static std::string_view text_of(const json::value* value)
		{
			return value && value->is_string() ? std::string_view(value->as_string()) : std::string_view{};
		}

		std::string check_component(const component& held) const
		{
			std::shared_ptr<const desc::desc_base> parent;
			if (held.parent_desc.is_valid()) {
				auto loaded = m_assembler.get_resource_system().require_sync<desc::desc_base>(held.parent_desc.get_tag());
				if (loaded.is_ready()) parent = loaded.get();
			}
			const std::string type = held.type_name.empty() && parent ? std::string{ parent->get_type() } : held.type_name;
			// An embedded world has a root of its own.
			if (type.empty() || type == k_world_type) return {};
			const json::object values = scn::compose_component_json(held, parent.get(), m_descs);
			if (type == scn::screen_anchor_desc::__type) {
				const json::array* path = path_of(values.if_contains("target_path"));
				return path ? by_path("target_path", *path, text_of(values.if_contains("target_context"))) : std::string{};
			}
			if (type == scn::world_display_desc::__type) {
				const json::array* camera = path_of(values.if_contains("camera"));
				const std::string_view world = text_of(values.if_contains("world"));
				return camera && !world.empty() ? by_path("camera", *camera, world) : std::string{};
			}
			const desc::type_schema* schema = m_descs.find_schema(type);
			if (!schema) return check_entity_refs(values, {}, 0);
			if (std::string why = check_node_refs(*schema, values, {}, 0); !why.empty()) return why;
			return check_entity_refs(with_defaults(*schema, values), {}, 0);
		}

		// A field written in part shows its shape only with the rest of it.
		static json::value with_defaults(const desc::type_schema& schema, const json::object& values)
		{
			json::value whole = json::object{};
			for (const desc::field_schema& field : schema.fields) {
				if (!field.default_value.is_object()) continue;
				desc::json_pointer_set(whole, field.key.starts_with('/') ? field.key : "/" + field.key, field.default_value);
			}
			desc::json_deep_merge(whole.as_object(), values);
			return whole;
		}

		// ecs::entity_ref: {context, path}, whatever component of a module holds it and however deep.
		static bool is_entity_ref(const json::object& object)
		{
			const json::value* context = object.if_contains("context");
			const json::value* path = object.if_contains("path");
			return object.size() == 2 && context && context->is_string() && path && path->is_array()
				&& std::ranges::all_of(path->as_array(), [](const json::value& id) { return id.is_int64() || id.is_uint64(); });
		}

		static std::string check_entity_refs(const json::value& value, const std::string& at, int depth)
		{
			if (depth > k_max_depth) return {};
			if (const json::object* object = value.if_object()) {
				if (is_entity_ref(*object)) {
					const json::array* path = path_of(object->if_contains("path"));
					return path ? by_path(at + ".path", *path, text_of(object->if_contains("context"))) : std::string{};
				}
				if (depth > 0 && object->contains("__type")) return {};
				for (const auto& field : *object) {
					const std::string name = at.empty() ? std::string(field.key()) : at + "." + std::string(field.key());
					if (std::string why = check_entity_refs(field.value(), name, depth + 1); !why.empty()) return why;
				}
			} else if (const json::array* items = value.if_array()) {
				for (std::size_t index = 0; index < items->size(); ++index) {
					std::string why = check_entity_refs((*items)[index], std::format("{}[{}]", at, index), depth + 1);
					if (!why.empty()) return why;
				}
			}
			return {};
		}

		std::string check_id(const std::string& field, const json::value& value) const
		{
			const std::optional<std::uint64_t> id = value.is_string() ? desc::parse_node_id(value.as_string()) : std::nullopt;
			if (!id || *id == desc::invalid_node_id || m_inside.contains(*id)) return {};
			return std::format("names a node outside this one: {} = {}", field, desc::format_node_id(*id));
		}

		std::string check_value(desc::field_kind kind, const std::string& ref_type, const json::value& value, const std::string& name,
			int depth) const
		{
			if (kind == desc::field_kind::node_ref) return check_id(name, value);
			if (kind != desc::field_kind::structure) return {};
			const desc::type_schema* inner = m_descs.find_schema(ref_type);
			return inner ? check_node_refs(*inner, value, name + ".", depth + 1) : std::string{};
		}

		std::string check_node_refs(const desc::type_schema& schema, const json::value& values, const std::string& at, int depth) const
		{
			if (depth > k_max_depth) return {};
			for (const desc::field_schema& field : schema.fields) {
				const json::value* value = field_value(values, field.key);
				if (!value) continue;
				const std::string name = at + shown_key(field.key);
				std::string why;
				if (field.kind == desc::field_kind::array && value->is_array()) {
					for (std::size_t index = 0; index < value->as_array().size() && why.empty(); ++index) {
						why = check_value(field.element, field.ref_type, value->as_array()[index], std::format("{}[{}]", name, index), depth);
					}
				} else if (field.kind == desc::field_kind::map && value->is_object()) {
					for (const auto& item : value->as_object()) {
						why = check_value(field.element, field.ref_type, item.value(), name + "." + std::string(item.key()), depth);
						if (!why.empty()) break;
					}
				} else {
					why = check_value(field.kind, field.ref_type, *value, name, depth);
				}
				if (!why.empty()) return why;
			}
			return {};
		}

		const scn::ecs_assembler& m_assembler;
		const desc::desc_system& m_descs;
		std::unordered_set<std::uint64_t> m_inside;
	};

	// What `record` of a node above changes, for a person.
	std::string shown_record(const scn::override_record& record)
	{
		if (record.op == scn::override_op::add_node) return "adds to a child of it";
		return std::format("{} '{}{}'", record.op == scn::override_op::remove ? "removes" : "sets", record.component, record.path);
	}

	bool adds_to_a_child(const scn::override_record& record, const prefab_node& node)
	{
		if (record.op != scn::override_op::add_node || !record.value.is_object()) return false;
		const json::value* raw = record.value.as_object().if_contains("__id");
		const std::optional<std::uint64_t> id = raw && raw->is_string() ? desc::parse_node_id(raw->as_string()) : std::nullopt;
		return id && std::ranges::find(node.children, *id, &prefab_node::node_id) != node.children.end();
	}

	void collect_prefabs(const prefab_node& node, std::vector<std::string>& out)
	{
		for (const auto& [key, held] : node.components) {
			const bool prefab = held.type_name == scn::prefab_desc::__type
				|| (held.parent_desc.is_ready() && held.parent_desc->get_type() == scn::prefab_desc::__type);
			if (prefab && held.parent_desc.is_valid()) out.emplace_back(held.parent_desc.get_tag().view());
		}
		for (const prefab_node& child : node.children) collect_prefabs(child, out);
	}
}

std::string edt::prefab_from_node::refusal(const scn::ecs_assembler& assembler, const prefab_node& node, std::size_t nesting_limit)
{
	if (is_instance(node)) {
		return std::format("'{}' is an instance of a prefab already: use Create Variant on its prefab", node.name);
	}
	if (std::string why = memory_refusal(node); !why.empty()) return why;
	prefab_node whole;
	// The new prefab is one level more around everything below.
	if (nesting_limit == 0 || !expander(assembler, nesting_limit - 1).expand(node, whole)) {
		return std::format("the prefabs below '{}' would be nested deeper than {} (project setting prefab_limits.nesting_depth) "
			"or have too many nodes", node.name, nesting_limit);
	}
	return reference_check(assembler, whole).check(whole);
}

std::string edt::prefab_from_node::outer_record_refusal(const prefab_node& world_root, std::span<const std::uint64_t> path)
{
	std::vector<const prefab_node*> above{ &world_root };
	for (const std::uint64_t id : path) {
		const auto child = std::ranges::find(above.back()->children, id, &prefab_node::node_id);
		if (child == above.back()->children.end()) return {};
		above.push_back(&*child);
	}
	const prefab_node& node = *above.back();
	above.pop_back();
	for (std::size_t depth = 0; depth < above.size(); ++depth) {
		const std::span<const std::uint64_t> rest = path.subspan(depth);
		for (const scn::override_record& record : above[depth]->overrides) {
			if (record.target.size() < rest.size() || !std::equal(rest.begin(), rest.end(), record.target.begin())) continue;
			const std::span<const std::uint64_t> below = std::span(record.target).subspan(rest.size());
			const bool of_the_node = below.empty()
				&& ((!record.component.empty() && record.component != scn::transform_pseudo_component) || adds_to_a_child(record, node));
			// Records of the node win over those from above now; in the prefab they would come first and lose.
			const bool order_changes = std::ranges::any_of(node.overrides, [&](const scn::override_record& own) {
				return std::ranges::equal(own.target, below)
					&& (own.component == record.component || own.component.empty() || record.component.empty());
			});
			if (!of_the_node && !order_changes) continue;
			return std::format("an override of '{}' {} on '{}', which would not work on an instance: move it into the node first",
				above[depth]->name.empty() ? std::string{ "the world's root" } : above[depth]->name, shown_record(record), node.name);
		}
	}
	return {};
}

scn::prefab_desc edt::prefab_from_node::content_of(const prefab_node& node)
{
	scn::prefab_desc prefab;
	prefab_node& root = prefab.get_root();
	root.components = node.components;
	root.children = node.children;
	root.overrides = node.overrides;
	return prefab;
}

edt::prefab_from_node::prefab_node edt::prefab_from_node::instance_of(const prefab_node& node, res::res_handle<desc::desc_base> prefab,
	std::string_view name)
{
	std::string key(name);
	for (int number = 2; node.components.contains(key) || key == scn::transform_pseudo_component; ++number) {
		key = std::format("{}_{}", name, number);
	}
	prefab_node instance;
	instance.name = node.name;
	instance.node_id = node.node_id;
	instance.position = node.position;
	instance.rotation = node.rotation;
	instance.scale = node.scale;
	instance.has_transform = true;
	component& reference = instance.components[key];
	// Named, so a spawn says when the file is not there.
	reference.type_name = scn::prefab_desc::__type;
	reference.parent_desc = std::move(prefab);
	return instance;
}

std::vector<std::string> edt::instantiated_prefabs(const scn::prefab_desc::prefab_node& root)
{
	std::vector<std::string> out;
	collect_prefabs(root, out);
	std::ranges::sort(out);
	const auto repeated = std::ranges::unique(out);
	out.erase(repeated.begin(), repeated.end());
	return out;
}
