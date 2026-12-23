#include <snk/asset_references/arf_references.h>
#include <snk/desc/desc_json_ops.h>
#include <snk/desc/desc_schema.h>
#include <snk/desc/desc_system.h>
#include <snk/resource/res_diagnostics.h>
#include <snk/model_codec/res_reference.h>
#include <snk/model_codec/res_tag.h>
#include <boost/json.hpp>
#include <algorithm>
#include <iterator>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace json = boost::json;

namespace
{
	// Typed objects inside typed objects: deeper than any file the editor writes.
	constexpr int k_max_depth = 128;

	// Takes json::string_view: a key_value_pair's key() is one, and a `const json::string&` parameter would copy it into a
	// temporary that the returned view outlives.
	std::string_view view_of(json::string_view text)
	{
		return std::string_view(text.data(), text.size());
	}

	std::string token_of(json::string_view key)
	{
		return res::json_pointer_token(view_of(key));
	}

	bool is_reference_shaped(const json::object& object)
	{
		return !object.empty() && std::ranges::all_of(object, [](const auto& member) {
			const std::string_view key = view_of(member.key());
			return key == "guid" || key == "path";
		});
	}

	// The schemes a file of the project can be named by: res://, and engine:// for #891.
	bool names_project_file(std::string_view value)
	{
		return value.starts_with("res://") || value.starts_with("engine://");
	}

	bool is_other_text(std::string_view value)
	{
		return !value.empty() && !names_project_file(value);
	}

	// A node of a prefab, or a prefab's root: its "components" map names each component by its type.
	bool is_prefab_node(const json::object& object, std::string_view type)
	{
		return type == "prefab_desc" || object.contains("__id") || object.contains("transform") || object.contains("children");
	}

	struct collector
	{
		std::vector<arf::raw_reference>& out;
		bool (*names_wanted_file)(std::string_view);
		// Whether a {guid, path} counts by its guid, whatever its path names.
		bool guids_count;

		void add(std::string pointer, std::string path, std::optional<res::asset_id> guid, const std::string& owner_type,
			const std::string& owner_pointer, arf::reference_place place)
		{
			out.push_back(arf::raw_reference{ std::move(pointer), std::move(path), guid, owner_type, owner_pointer, place });
		}

		void text(std::string_view value, const std::string& pointer, const std::string& owner_type, const std::string& owner_pointer,
			arf::reference_place place)
		{
			if (!names_wanted_file(value)) return;
			add(pointer, std::string(value), std::nullopt, owner_type, owner_pointer, place);
		}

		// `object` has no key but "guid" and "path" (is_reference_shaped), so the copy is small.
		void reference(const json::object& object, const std::string& pointer, const std::string& owner_type, const std::string& owner_pointer,
			arf::reference_place place)
		{
			const auto read = res::reference_from_json(json::value(object));
			if (!read) return;
			const bool has_guid = !read->guid.is_nil();
			if ((has_guid && guids_count) || names_wanted_file(read->path.view())) {
				add(pointer, std::string(read->path.view()), has_guid ? std::optional{ read->guid } : std::nullopt, owner_type, owner_pointer, place);
			}
		}

		void value(const json::value& item, const std::string& pointer, const std::string& owner_type, const std::string& owner_pointer, int depth)
		{
			if (depth > k_max_depth) return;
			if (const json::string* string = item.if_string()) {
				text(view_of(*string), pointer, owner_type, owner_pointer, arf::reference_place::value);
			} else if (const json::object* object = item.if_object()) {
				members(*object, pointer, owner_type, owner_pointer, depth);
			} else if (const json::array* items = item.if_array()) {
				// Numeric payloads (geometry) can be megabytes long: a number costs one look and no pointer. A list of
				// the person's own JSON may mix numbers and tags (#1525), so every element is looked at.
				for (std::size_t i = 0; i < items->size(); ++i) {
					const json::value& element = (*items)[i];
					if (element.is_number() || element.is_bool() || element.is_null()) continue;
					value(element, pointer + "/" + std::to_string(i), owner_type, owner_pointer, depth + 1);
				}
			}
		}

		void members(const json::object& object, const std::string& pointer, const std::string& outer_type, const std::string& outer_pointer, int depth)
		{
			const json::value* type = object.if_contains("__type");
			if (!type && is_reference_shaped(object)) {
				reference(object, pointer, outer_type, outer_pointer, arf::reference_place::value);
				return;
			}
			const bool typed = type && type->is_string();
			const std::string owner_type = typed ? std::string(view_of(type->as_string())) : outer_type;
			const std::string& owner_pointer = typed ? pointer : outer_pointer;
			const bool prefab_node = is_prefab_node(object, typed ? std::string_view(owner_type) : std::string_view{});
			for (const auto& member : object) {
				const std::string_view key = view_of(member.key());
				const std::string at = pointer + "/" + token_of(member.key());
				if (key == "__parent") {
					if (const json::string* parent = member.value().if_string()) {
						text(view_of(*parent), at, owner_type, owner_pointer, arf::reference_place::parent);
					} else if (const json::object* written = member.value().if_object(); written && is_reference_shaped(*written)) {
						reference(*written, at, owner_type, owner_pointer, arf::reference_place::parent);
					}
					continue;
				}
				if (key.starts_with("__")) continue;
				// The components of a prefab node: one given as a tag is the desc it is made of; one without "__type" is of
				// the type its key names, as the prefab loader reads it.
				if (prefab_node && key == "components" && member.value().is_object()) {
					for (const auto& component : member.value().as_object()) {
						const std::string component_at = at + "/" + token_of(component.key());
						if (const json::string* tag = component.value().if_string()) {
							text(view_of(*tag), component_at, owner_type, owner_pointer, arf::reference_place::component);
						} else if (const json::object* written = component.value().if_object(); written && is_reference_shaped(*written)) {
							reference(*written, component_at, owner_type, owner_pointer, arf::reference_place::component);
						} else if (component.value().is_object()) {
							members(component.value().as_object(), component_at, std::string(view_of(component.key())), component_at, depth + 1);
						} else {
							value(component.value(), component_at, owner_type, owner_pointer, depth + 1);
						}
					}
					continue;
				}
				value(member.value(), at, owner_type, owner_pointer, depth + 1);
			}
		}
	};

	bool is_tag_kind(desc::field_kind kind)
	{
		return kind == desc::field_kind::res_tag || kind == desc::field_kind::desc_ref;
	}

	// The field of a res_tag or desc_ref value that `tokens` (a pointer inside an object of `schema`) name: the field itself,
	// the list or map it is an element of, or such a field in a structure, by every key a field is read under. Null: none.
	const desc::field_schema* reference_field_at(const desc::desc_system& descs, const desc::type_schema& schema, std::span<const std::string> tokens, int depth)
	{
		if (tokens.empty() || depth > 32) return nullptr;
		std::vector<std::string> key_tokens;
		for (const desc::field_schema& field : schema.fields) {
			std::vector<std::string_view> keys{ field.key };
			for (const std::string& alias : field.read_aliases) keys.push_back(alias);
			for (const std::string_view key : keys) {
				if (!desc::json_pointer_tokens(key, key_tokens) || key_tokens.empty() || key_tokens.size() > tokens.size()
					|| !std::equal(key_tokens.begin(), key_tokens.end(), tokens.begin())) {
					continue;
				}
				const std::span<const std::string> rest = tokens.subspan(key_tokens.size());
				if (rest.empty()) return is_tag_kind(field.kind) ? &field : nullptr;
				// A string inside the person's own JSON is a tag where it names one (#1525): the collector keeps only
				// those.
				if (field.kind == desc::field_kind::custom && field.free_json) return &field;
				if (field.kind == desc::field_kind::array || field.kind == desc::field_kind::map) {
					if (rest.size() == 1) return is_tag_kind(field.element) ? &field : nullptr;
					if (field.element != desc::field_kind::structure) return nullptr;
					const desc::type_schema* nested = descs.find_schema(field.ref_type);
					return nested ? reference_field_at(descs, *nested, rest.subspan(1), depth + 1) : nullptr;
				}
				if (field.kind == desc::field_kind::structure) {
					const desc::type_schema* nested = descs.find_schema(field.ref_type);
					return nested ? reference_field_at(descs, *nested, rest, depth + 1) : nullptr;
				}
				return nullptr;
			}
		}
		return nullptr;
	}

	// The schema field `reference` stands in; null when no schema knows it.
	const desc::field_schema* field_of(const arf::raw_reference& reference, const desc::desc_system& descs)
	{
		if (reference.owner_type.empty() || !reference.json_pointer.starts_with(reference.owner_pointer)) return nullptr;
		const desc::type_schema* schema = descs.find_schema(reference.owner_type);
		std::vector<std::string> tokens;
		const std::string_view inside = std::string_view(reference.json_pointer).substr(reference.owner_pointer.size());
		return schema && desc::json_pointer_tokens(inside, tokens) ? reference_field_at(descs, *schema, tokens, 0) : nullptr;
	}
}

std::vector<arf::raw_reference> arf::collect_raw_references(const json::value& document)
{
	std::vector<raw_reference> out;
	collector{ out, names_project_file, true }.value(document, {}, {}, {}, 0);
	return out;
}

std::vector<arf::raw_reference> arf::collect_other_strings(const json::value& document)
{
	std::vector<raw_reference> out;
	collector{ out, is_other_text, false }.value(document, {}, {}, {}, 0);
	return out;
}

std::string_view arf::usage_kind_name(usage_kind kind)
{
	switch (kind) {
	case usage_kind::field: return "field";
	case usage_kind::parent: return "parent";
	case usage_kind::component: return "component";
	case usage_kind::loose: return "loose";
	case usage_kind::manifest: return "manifest";
	}
	return "loose";
}

std::optional<arf::usage_kind> arf::classify_reference(const raw_reference& reference, const desc::desc_system* descs)
{
	if (reference.place == reference_place::parent) return usage_kind::parent;
	if (reference.place == reference_place::component) return usage_kind::component;
	if (descs && field_of(reference, *descs)) return usage_kind::field;
	if (reference.guid) return usage_kind::loose;
	const res::tag path{ reference.path };
	if (is_engine_protocol(path.protocol())) return usage_kind::loose;
	return std::nullopt;
}

bool arf::is_engine_protocol(std::string_view protocol)
{
	static constexpr std::string_view k_protocols[] = { "res", "engine", "memory", "user", "edt", "code", "cache", "mod" };
	return std::ranges::find(k_protocols, protocol) != std::end(k_protocols);
}

bool arf::takes_reference(const raw_reference& reference, const desc::desc_system& descs)
{
	if (reference.place != reference_place::value) return true;
	const desc::field_schema* field = field_of(reference, descs);
	return field && (is_tag_kind(field->kind) || is_tag_kind(field->element));
}

std::string arf::expected_type(const raw_reference& reference, const desc::desc_system& descs)
{
	const desc::field_schema* field = reference.place == reference_place::value ? field_of(reference, descs) : nullptr;
	return field ? field->ref_type : std::string{};
}
