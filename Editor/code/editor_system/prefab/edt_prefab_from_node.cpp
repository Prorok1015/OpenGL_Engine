#include "edt_prefab_from_node.h"
#include <snk/desc/desc_node_id.h>
#include <snk/desc/desc_schema.h>
#include <snk/desc/desc_system.h>
#include <snk/scene/scn_screen_anchor_desc.h>
#include <boost/json.hpp>
#include <algorithm>
#include <format>
#include <optional>
#include <string_view>
#include <unordered_set>
#include <vector>

namespace json = boost::json;

namespace
{
	using prefab_node = edt::prefab_from_node::prefab_node;
	using component = scn::prefab_desc::prefab_comp_node;

	constexpr std::string_view k_anchor_path = "target_path";
	constexpr std::string_view k_anchor_context = "target_context";
	constexpr std::string_view k_memory = "memory://";
	constexpr int k_max_depth = 32;

	void collect_ids(const prefab_node& node, std::unordered_set<std::uint64_t>& ids)
	{
		ids.insert(node.node_id);
		for (const prefab_node& child : node.children) collect_ids(child, ids);
	}

	bool is_instance(const prefab_node& node)
	{
		return std::ranges::any_of(node.components, [](const auto& entry) {
			const component& held = entry.second;
			if (held.type_name == scn::prefab_desc::__type) return true;
			return held.parent_desc.is_ready() && held.parent_desc->get_type() == scn::prefab_desc::__type;
		});
	}

	std::string type_of(const component& held)
	{
		if (!held.type_name.empty() || !held.parent_desc.is_ready()) return held.type_name;
		return std::string{ held.parent_desc->get_type() };
	}

	// The first string of `value` that starts with memory://, wherever it is.
	std::optional<std::string> memory_tag_in(const json::value& value, int depth = 0)
	{
		if (depth > k_max_depth) return std::nullopt;
		if (const json::string* text = value.if_string()) {
			return std::string_view(*text).starts_with(k_memory) ? std::optional{ std::string(*text) } : std::nullopt;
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

	std::optional<std::vector<std::uint64_t>> path_in(const json::value& value)
	{
		const json::array* items = value.if_array();
		if (!items) return std::nullopt;
		std::vector<std::uint64_t> path;
		for (const json::value& item : *items) {
			if (!item.is_number()) return std::nullopt;
			path.push_back(item.to_number<std::uint64_t>());
		}
		return path;
	}

	struct checker
	{
		const desc::desc_system& descs;
		std::span<const std::uint64_t> root;
		std::unordered_set<std::uint64_t> inside;

		static std::string text_of(std::span<const std::uint64_t> path)
		{
			std::string text;
			for (const std::uint64_t id : path) text += "/" + desc::format_node_id(id);
			return text;
		}

		// `path` leads from the root of a world: inside when it goes through the node.
		bool leads_inside(std::span<const std::uint64_t> path) const
		{
			return path.size() >= root.size() && std::equal(root.begin(), root.end(), path.begin());
		}

		static std::string names_outside(const prefab_node& node, std::string_view key, std::string_view field, std::string_view target)
		{
			return std::format("the component '{}' of '{}' names a node outside this one: {} = {}", key, node.name, field, target);
		}

		std::string check_anchor(const prefab_node& node, std::string_view key, const json::value* path_value, const json::value* context) const
		{
			const auto path = path_value ? path_in(*path_value) : std::nullopt;
			if (!path || path->empty()) return {};
			const bool other_world = context && context->is_string() && !context->as_string().empty();
			if (!other_world && leads_inside(*path)) return {};
			const std::string world = other_world ? std::format(" of the world '{}'", std::string_view(context->as_string())) : std::string{};
			return names_outside(node, key, k_anchor_path, text_of(*path) + world);
		}

		std::string check_id(const prefab_node& node, std::string_view key, const std::string& field, const json::value& value) const
		{
			const std::optional<std::uint64_t> id = value.is_string() ? desc::parse_node_id(value.as_string()) : std::nullopt;
			if (!id || *id == desc::invalid_node_id || inside.contains(*id)) return {};
			return names_outside(node, key, field, desc::format_node_id(*id));
		}

		std::string check_fields(const prefab_node& node, std::string_view key, const desc::type_schema& schema, const json::object& values,
			const std::string& at, int depth) const
		{
			if (depth > k_max_depth) return {};
			for (const desc::field_schema& field : schema.fields) {
				const json::value* value = values.if_contains(field.key);
				if (!value) continue;
				const std::string name = at + field.key;
				if (field.kind == desc::field_kind::node_ref) {
					if (std::string why = check_id(node, key, name, *value); !why.empty()) return why;
				}
				const auto check_item = [&](const json::value& item, const std::string& item_name) -> std::string {
					if (field.element == desc::field_kind::node_ref) return check_id(node, key, item_name, item);
					const desc::type_schema* inner = field.element == desc::field_kind::structure ? descs.find_schema(field.ref_type) : nullptr;
					return inner && item.is_object() ? check_fields(node, key, *inner, item.as_object(), item_name + ".", depth + 1) : std::string{};
				};
				if (field.kind == desc::field_kind::structure && value->is_object()) {
					const desc::type_schema* inner = descs.find_schema(field.ref_type);
					if (!inner) continue;
					if (std::string why = check_fields(node, key, *inner, value->as_object(), name + ".", depth + 1); !why.empty()) return why;
				} else if (field.kind == desc::field_kind::array && value->is_array()) {
					std::size_t index = 0;
					for (const json::value& item : value->as_array()) {
						if (std::string why = check_item(item, std::format("{}[{}]", name, index++)); !why.empty()) return why;
					}
				} else if (field.kind == desc::field_kind::map && value->is_object()) {
					for (const auto& item : value->as_object()) {
						const std::string item_name = std::format("{}.{}", name, std::string_view(item.key()));
						if (std::string why = check_item(item.value(), item_name); !why.empty()) return why;
					}
				}
			}
			return {};
		}

		std::string check(const prefab_node& node) const
		{
			for (const auto& [key, held] : node.components) {
				std::optional<std::string> memory = memory_tag_in(json::value(held.overrides));
				if (held.parent_desc.is_valid() && held.parent_desc.get_tag().view().starts_with(k_memory)) {
					memory = std::string(held.parent_desc.get_tag().view());
				}
				if (memory) {
					return std::format("the component '{}' of '{}' refers to {}, which is no file of the project",
						key, node.name, *memory);
				}
				const std::string type = type_of(held);
				if (type == scn::screen_anchor_desc::__type) {
					const json::value* target = held.overrides.if_contains(k_anchor_path);
					const json::value* context = held.overrides.if_contains(k_anchor_context);
					if (std::string why = check_anchor(node, key, target, context); !why.empty()) return why;
				}
				if (const desc::type_schema* schema = descs.find_schema(type)) {
					if (std::string why = check_fields(node, key, *schema, held.overrides, {}, 0); !why.empty()) return why;
				}
			}
			for (const scn::override_record& record : node.overrides) {
				if (const auto memory = memory_tag_in(record.value)) {
					return std::format("an override of '{}' refers to {}, which is no file of the project", node.name, *memory);
				}
				const json::object* fields = record.value.if_object();
				const bool names_path = record.path == std::format("/{}", k_anchor_path);
				const json::value* path = names_path ? &record.value : fields ? fields->if_contains(k_anchor_path) : nullptr;
				const json::value* context = fields ? fields->if_contains(k_anchor_context) : nullptr;
				if (std::string why = check_anchor(node, record.component, path, context); !why.empty()) return why;
			}
			for (const prefab_node& child : node.children) {
				if (std::string why = check(child); !why.empty()) return why;
			}
			return {};
		}
	};
}

std::string edt::prefab_from_node::refusal(const desc::desc_system& descs, const prefab_node& node, std::span<const std::uint64_t> path)
{
	if (is_instance(node)) {
		return std::format("'{}' is an instance of a prefab already: use Create Variant on its prefab", node.name);
	}
	checker check{ descs, path, {} };
	collect_ids(node, check.inside);
	return check.check(node);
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
	const std::string& key)
{
	prefab_node instance;
	instance.name = node.name;
	instance.node_id = node.node_id;
	instance.position = node.position;
	instance.rotation = node.rotation;
	instance.scale = node.scale;
	instance.has_transform = true;
	instance.components[key].parent_desc = std::move(prefab);
	return instance;
}
