#include "edt_scene_commands.h"
#include "edt_mesh_base_shapes.h"
#include "edt_override_edit.h"
#include "edt_prefab_from_node.h"
#include "edt_preview_clip.h"
#include "edt_reference.h"
#include "edt_scene_document.h"
#include "edt_scene_ref.h"
#include "edt_document_cast.h"
#include <snk/editor/edt_document_manager.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/editor/edt_selection_service.h>
#include <snk/command/cmd_json_schema.h>
#include <snk/common/engine_assert.h>
#include <snk/desc/desc_json_ops.h>
#include <snk/desc/desc_node_id.h>
#include <snk/desc/desc_schema_ops.h>
#include <snk/desc/desc_system.h>
#include <snk/ecs/ecs_system.h>
#include <snk/resource/res_diagnostics.h>
#include <snk/resource/res_system.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/level/scn_world_desc.h>
#include <snk/scene/scn_timeline_desc.h>
#include <snk/scene/scn_timeline_player.h>
#include <snk/scene/scn_timeline_player_desc.h>
#include <boost/json.hpp>
#include <glm/vec3.hpp>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {
	namespace json = boost::json;
	using prefab_node = scn::prefab_desc::prefab_node;
	using mutable_location = edt::scene_ref::location<prefab_node>;

	constexpr std::string_view inside_instance = "inside a prefab instance only component.set and transform.set work: nodes and components are added or removed in the prefab itself";

	json::value parse_schema(std::string_view text)
	{
		boost::system::error_code ec;
		json::value parsed = json::parse(edt::scene_ref::with_ref(std::string(text)), ec);
		ASSERT_MSG(!ec, "a scene command schema is not JSON: {}", ec.message());
		return parsed;
	}

	cmd::result failure(const char* code, std::string message)
	{
		return cmd::result::failure(code, std::move(message));
	}

	// RFC 7386: objects merge key by key, null removes the key, anything else replaces. One departure: an object that the
	// patch leaves empty (it had nothing, or only what the nulls took away) is not kept, so a patch that changes nothing
	// ({"transform":{}}, {"transform":{"position":null}} without an override) leaves the object as it was.
	json::value merge_patch(json::value target, const json::value& patch)
	{
		if (!patch.is_object()) return patch;
		if (!target.is_object()) target = json::object{};
		json::object& object = target.as_object();
		for (const auto& [key, value] : patch.as_object()) {
			if (value.is_null()) {
				object.erase(key);
				continue;
			}
			const json::value* current = object.if_contains(key);
			json::value merged = merge_patch(current ? *current : json::value{}, value);
			const bool had_content = current && current->is_object() && !current->as_object().empty();
			if (value.is_object() && merged.is_object() && merged.as_object().empty() && (!current || had_content)) {
				object.erase(key);
				continue;
			}
			object[key] = std::move(merged);
		}
		return target;
	}

	// The fields of a new component: no null (a null only clears, and there is nothing to clear), and no object left empty
	// by that.
	void strip_nulls(json::object& object)
	{
		for (auto it = object.begin(); it != object.end();) {
			if (it->value().is_null()) {
				it = object.erase(it);
				continue;
			}
			if (it->value().is_object()) {
				const bool had_content = !it->value().as_object().empty();
				strip_nulls(it->value().as_object());
				if (had_content && it->value().as_object().empty()) {
					it = object.erase(it);
					continue;
				}
			}
			++it;
		}
	}

	bool is_tag_kind(desc::field_kind kind)
	{
		return kind == desc::field_kind::res_tag || kind == desc::field_kind::desc_ref;
	}

	// Why a tag the patch puts into a tag field is a reference a desc may not hold (#697), or empty. An empty string clears.
	std::string reference_refusal(const json::string& text, std::string_view owner_protocol)
	{
		if (text.empty()) return {};
		const res::tag reference{ std::string(text.data(), text.size()) };
		if (reference.protocol().empty()) return res::no_protocol_reason(reference);
		return res::reference_problem(reference, owner_protocol);
	}

	struct reference_issue
	{
		std::string path; // below the field that holds it, '/'-separated; empty for the value itself
		std::string why;
	};

	// What the walk over a patch's references looks a guid up in, and what it saw.
	struct reference_scope
	{
		// Null: no guid is looked up, the path is what loads.
		const res::resource_system* index = nullptr;
		// Set for an agent's call while the asset index is not complete (#968): why a guid is not judged now.
		std::optional<std::string> index_wait;
		bool saw_guid = false;
	};

	// After every other check of the call passed: content with a guid waits for the asset index.
	std::optional<cmd::result> held_back(const reference_scope& scope)
	{
		if (scope.index_wait && scope.saw_guid) return cmd::result::failure(cmd::codes::busy, *scope.index_wait);
		return std::nullopt;
	}

	// A {guid, path} reference (EPIC-57 section 4.4) is held to the rule of #697 where it leads: the file that holds its
	// guid, else its path, after the agent's rule of edt_reference.h (#954): its form, then its path, then its guid.
	std::optional<reference_issue> reference_object_refusal(const json::value& value, reference_scope& scope,
		std::string_view owner_protocol)
	{
		if (edt::is_guid_reference(value.as_object())) scope.saw_guid = true;
		const res::resource_system* resources = scope.index;
		if (std::string why = edt::agent_reference_form_problem(value.as_object()); !why.empty()) return reference_issue{ {}, std::move(why) };
		const std::optional<edt::reference_target> target = edt::target_of(value, resources);
		if (!target) return reference_issue{ {}, "not a reference" };
		// The written path is what a game without an asset index loads: it follows the rule too, wherever the guid leads.
		if (const std::string written = edt::reference_path_text(value.as_object()); !written.empty()) {
			if (std::string why = reference_refusal(json::string(written), owner_protocol); !why.empty()) return reference_issue{ "path", std::move(why) };
		}
		if (std::string why = edt::agent_reference_guid_problem(value.as_object(), resources); !why.empty()) return reference_issue{ {}, std::move(why) };
		if (std::string why = reference_refusal(json::string(target->tag.view()), owner_protocol); !why.empty()) return reference_issue{ {}, std::move(why) };
		return std::nullopt;
	}

	std::optional<reference_issue> under(std::optional<reference_issue> issue, std::string_view step)
	{
		if (issue) issue->path = issue->path.empty() ? std::string(step) : std::format("{}/{}", step, issue->path);
		return issue;
	}

	// Inline descs inside inline descs: deeper than any shipped data, and a patch must not recurse without end.
	constexpr int k_max_inline_depth = 8;

	// The walk goes over the patch; `merged` is the same place in the component as it will be after the patch (null when
	// it has none), which names the type of an inline desc a partial patch leaves out (#740).
	std::optional<reference_issue> references_of(const desc::desc_system& descs, reference_scope& scope, const desc::type_schema& schema, const json::value& data,
		const json::value* merged, std::string_view owner_protocol, int depth);

	const json::value* merged_at(const json::value* merged, std::string_view pointer)
	{
		return merged ? desc::json_pointer_get(*merged, pointer) : nullptr;
	}

	const json::value* merged_item(const json::value* merged, std::size_t index)
	{
		const json::array* items = merged ? merged->if_array() : nullptr;
		return items && index < items->size() ? &(*items)[index] : nullptr;
	}

	const json::value* type_of_inline(const json::object& inline_desc, const json::value* merged)
	{
		if (const json::value* type = inline_desc.if_contains("__type"); type && type->is_string()) return type;
		const json::object* whole = merged ? merged->if_object() : nullptr;
		const json::value* type = whole ? whole->if_contains("__type") : nullptr;
		return type && type->is_string() ? type : nullptr;
	}

	// Mesh data is written by the editor with its binary file (EPIC-79), never through a scene edit.
	std::optional<reference_issue> mesh_refusal(std::string_view type_name, const desc::type_schema* schema)
	{
		const bool mesh = type_name == "geometry_desc" || type_name == "poly_mesh_desc"
			|| (schema && std::ranges::any_of(schema->fields, [](const desc::field_schema& field) { return field.kind == desc::field_kind::binary_ref; }));
		if (!mesh) return std::nullopt;
		return reference_issue{ {}, std::format("an inline '{}': mesh data is written by the editor, refer to a mesh file", type_name) };
	}

	// A tag, a {guid, path} reference, or a desc written inline: then its __parent and the references its own schema names,
	// since the desc_system loads them as it reads the inline copy. An inline desc of a type without a schema cannot be
	// checked, so it is refused.
	std::optional<reference_issue> reference_of(const desc::desc_system& descs, reference_scope& scope, const json::value& value, const json::value* merged,
		std::string_view owner_protocol, int depth)
	{
		if (const auto* text = value.if_string()) {
			if (std::string why = reference_refusal(*text, owner_protocol); !why.empty()) return reference_issue{ {}, std::move(why) };
			return std::nullopt;
		}
		const json::object* inline_desc = value.if_object();
		if (!inline_desc) return std::nullopt;
		// An object that names no type, nor does the component it patches (#740), is a {guid, path} reference.
		const json::value* type = type_of_inline(*inline_desc, merged);
		if (!type) return reference_object_refusal(value, scope, owner_protocol);
		if (depth >= k_max_inline_depth) return reference_issue{ {}, "inline descs nested too deep" };
		const std::string_view type_name(type->as_string());
		const desc::type_schema* schema = descs.find_schema(type_name);
		if (auto refused = mesh_refusal(type_name, schema)) return refused;
		if (!schema) return reference_issue{ {}, "an inline desc of a type without a schema: its references cannot be checked" };
		if (const json::value* parent = inline_desc->if_contains("__parent")) {
			if (auto issue = reference_of(descs, scope, *parent, nullptr, owner_protocol, depth + 1)) return under(std::move(issue), "__parent");
		}
		return references_of(descs, scope, *schema, value, merged, owner_protocol, depth + 1);
	}

	// A custom field's codec is opaque to the schema (the material's samplers): every string in it that names a protocol is
	// a tag the codec may load, and is held to the same rule. A string without one is not taken for a tag. An object with a
	// "__type" may be an inline desc the codec loads (an animation clip, a prefab node's components, #1180): it is held to
	// the rule of an inline desc in a desc_ref field, at the same depth.
	std::optional<reference_issue> tags_in(const desc::desc_system& descs, reference_scope& scope, const json::value& value,
		std::string_view owner_protocol, int depth)
	{
		if (const auto* text = value.if_string()) {
			// Judged as the codec would load it: res::tag normalizes the text first ("user:\\x" names user://).
			const res::tag reference{ std::string(text->data(), text->size()) };
			if (reference.protocol().empty()) return std::nullopt;
			if (std::string why = res::reference_problem(reference, owner_protocol); !why.empty()) return reference_issue{ {}, std::move(why) };
			return std::nullopt;
		}
		if (const auto* items = value.if_array()) {
			for (std::size_t i = 0; i < items->size(); ++i) {
				if (auto issue = tags_in(descs, scope, (*items)[i], owner_protocol, depth)) return under(std::move(issue), std::to_string(i));
			}
		}
		if (const auto* object = value.if_object()) {
			if (const json::value* type = object->if_contains("__type"); type && type->is_string()) {
				return reference_of(descs, scope, value, nullptr, owner_protocol, depth);
			}
			// Its "guid" names no protocol, so member by member only the path would be judged (#1947).
			if (edt::is_reference_in_custom_field(value)) return reference_object_refusal(value, scope, owner_protocol);
			for (const auto& member : *object) {
				if (auto issue = tags_in(descs, scope, member.value(), owner_protocol, depth)) return under(std::move(issue), std::string_view(member.key()));
			}
		}
		return std::nullopt;
	}

	std::optional<reference_issue> structure_references(const desc::desc_system& descs, reference_scope& scope, const desc::field_schema& field, const json::value& value,
		const json::value* merged, std::string_view owner_protocol, int depth)
	{
		const desc::type_schema* nested = value.is_object() ? descs.find_schema(field.ref_type) : nullptr;
		if (!nested) return std::nullopt;
		if (depth >= k_max_inline_depth) return reference_issue{ {}, "structures nested too deep" };
		return references_of(descs, scope, *nested, value, merged, owner_protocol, depth + 1);
	}

	std::optional<reference_issue> field_references(const desc::desc_system& descs, reference_scope& scope, const desc::field_schema& field, const json::value& value,
		const json::value* merged, std::string_view owner_protocol, int depth)
	{
		if (is_tag_kind(field.kind)) return reference_of(descs, scope, value, merged, owner_protocol, depth);
		if (field.kind == desc::field_kind::structure) return structure_references(descs, scope, field, value, merged, owner_protocol, depth);
		if (field.kind == desc::field_kind::custom) return tags_in(descs, scope, value, owner_protocol, depth);
		if (field.kind == desc::field_kind::map) {
			const json::object* entries = value.if_object();
			if (!entries) return std::nullopt;
			for (const auto& entry : *entries) {
				std::optional<reference_issue> issue;
				if (is_tag_kind(field.element)) issue = reference_of(descs, scope, entry.value(), nullptr, owner_protocol, depth);
				else if (field.element == desc::field_kind::structure) issue = structure_references(descs, scope, field, entry.value(), nullptr, owner_protocol, depth);
				else if (field.element == desc::field_kind::custom) issue = tags_in(descs, scope, entry.value(), owner_protocol, depth);
				if (issue) return under(std::move(issue), res::json_pointer_token(std::string_view(entry.key().data(), entry.key().size())));
			}
			return std::nullopt;
		}
		const json::array* items = value.if_array();
		if (field.kind != desc::field_kind::array || !items) return std::nullopt;
		for (std::size_t i = 0; i < items->size(); ++i) {
			std::optional<reference_issue> issue;
			if (is_tag_kind(field.element)) issue = reference_of(descs, scope, (*items)[i], merged_item(merged, i), owner_protocol, depth);
			else if (field.element == desc::field_kind::structure) issue = structure_references(descs, scope, field, (*items)[i], merged_item(merged, i), owner_protocol, depth);
			else if (field.element == desc::field_kind::custom) issue = tags_in(descs, scope, (*items)[i], owner_protocol, depth);
			if (issue) return under(std::move(issue), std::to_string(i));
		}
		return std::nullopt;
	}

	// Every reference `data` (a patch or a whole component of `schema`) holds, in its own fields and through structures,
	// arrays and inline descs, read where the desc reads it: the field's key or one of its read aliases.
	std::optional<reference_issue> references_of(const desc::desc_system& descs, reference_scope& scope, const desc::type_schema& schema, const json::value& data,
		const json::value* merged, std::string_view owner_protocol, int depth)
	{
		for (const desc::field_schema& field : schema.fields) {
			std::vector<std::string> pointers{ field.key };
			for (const std::string& alias : field.read_aliases) pointers.push_back(alias);
			for (const std::string& pointer : pointers) {
				const json::value* value = desc::json_pointer_get(data, pointer);
				if (!value || value->is_null()) continue;
				if (auto issue = field_references(descs, scope, field, *value, merged_at(merged, pointer), owner_protocol, depth)) {
					return under(std::move(issue), std::string_view(pointer).substr(1));
				}
			}
		}
		return std::nullopt;
	}

	// A {guid, path} reference a patch puts into a reference field: no __type, and good as a reference.
	bool is_patch_reference(const json::value& value)
	{
		return edt::is_reference_object(value) && edt::reference_object_problem(value.as_object()).empty();
	}

	// A value the patch gives a reference field replaces what is there whole when either is a {guid, path} reference
	// (EPIC-57 section 4.4): a reference merged into an inline desc would keep its __type and the old desc would load, into
	// another reference it would keep the old guid, and an inline desc merged into a reference would mix the two. The form
	// of the patch, of the base and the kind of the field decide. `patch` is the part of the patch at `at`; `base` and
	// `edited` are whole components.
	void replace_references(const desc::desc_system& descs, const desc::type_schema& schema, const json::value& patch, const json::value& base,
		json::value& edited, const std::string& at, int depth)
	{
		if (depth >= k_max_inline_depth) return;
		const auto replaces = [&](const json::value& given, const std::string& where) {
			if (is_patch_reference(given)) return true;
			const json::value* was = desc::json_pointer_get(base, where);
			return was && is_patch_reference(*was) && given.as_object().contains("__type");
		};
		for (const desc::field_schema& field : schema.fields) {
			std::vector<std::string> pointers{ field.key };
			for (const std::string& alias : field.read_aliases) pointers.push_back(alias);
			for (const std::string& pointer : pointers) {
				const json::value* value = desc::json_pointer_get(patch, pointer);
				if (!value || !value->is_object()) continue;
				const std::string where = at + pointer;
				if (is_tag_kind(field.kind)) {
					if (replaces(*value, where)) {
						desc::json_pointer_set(edited, where, *value);
					} else if (const json::value* type = type_of_inline(value->as_object(), desc::json_pointer_get(edited, where))) {
						if (const desc::type_schema* nested = descs.find_schema(std::string_view(type->as_string()))) {
							replace_references(descs, *nested, *value, base, edited, where, depth + 1);
						}
					}
				} else if (field.kind == desc::field_kind::structure) {
					if (const desc::type_schema* nested = descs.find_schema(field.ref_type)) replace_references(descs, *nested, *value, base, edited, where, depth + 1);
				} else if (field.kind == desc::field_kind::map) {
					const desc::type_schema* nested = field.element == desc::field_kind::structure ? descs.find_schema(field.ref_type) : nullptr;
					for (const auto& entry : value->as_object()) {
						if (!entry.value().is_object()) continue;
						const std::string item = where + "/" + res::json_pointer_token(std::string_view(entry.key().data(), entry.key().size()));
						if (is_tag_kind(field.element)) {
							if (replaces(entry.value(), item)) desc::json_pointer_set(edited, item, entry.value());
						} else if (nested) {
							replace_references(descs, *nested, entry.value(), base, edited, item, depth + 1);
						}
					}
				}
			}
		}
	}

	// `base` with `patch` applied (RFC 7386, merge_patch), a reference in it replacing what was there (replace_references).
	json::object patched_fields(const desc::desc_system& descs, const std::string& type, const json::object& base, const json::object& patch)
	{
		json::value edited = merge_patch(base, patch);
		if (const desc::type_schema* schema = descs.find_schema(type)) replace_references(descs, *schema, json::value(patch), json::value(base), edited, {}, 0);
		return std::move(edited.as_object());
	}

	// Every field the patch sets (null clears it, which always fits) must be a field of the type and fit it. The schema
	// publishes leaves ("/transform/position") and a patch nests them as objects; the check descends through those and
	// through structure fields, quietly, and names the full path of the first field that does not fit. Every reference in
	// it, nested ones and those of inline descs included, follows the rule of #697 for a desc of `owner_protocol` (the
	// level's), as it would when loaded.
	std::optional<cmd::result> check_fields(const desc::desc_system& descs, reference_scope& scope, const std::string& type, const json::object& patch,
		const json::object& edited, std::string_view owner_protocol)
	{
		const desc::type_schema* schema = descs.find_schema(type);
		if (!schema) {
			return failure(cmd::codes::invalid_args, std::format("'{}' has no schema: its fields cannot be checked", type));
		}
		if (const std::string blob = edt::override_edit::binary_ref_in_patch(descs.schemas(), *schema, patch); !blob.empty()) {
			return failure(cmd::codes::invalid_args, std::format("'{}' refuses: {} is a blob field (binary_ref): it is written only by saving the mesh",
				type, std::string_view(blob).substr(1)));
		}
		const desc::override_failure bad = desc::check_override_object(*schema, patch, &edited, &descs.schemas());
		if (bad.status != desc::override_status::valid) {
			const std::string expected = desc::override_expectation(*schema, bad, &descs.schemas());
			return failure(cmd::codes::invalid_args, std::format("'{}' refuses: {} ({}){}{}", type, std::string_view(bad.pointer).substr(1),
				bad.status == desc::override_status::stale ? "no such field" : "the value does not fit",
				expected.empty() ? "" : ": expected ", expected));
		}
		const json::value whole(edited);
		if (auto issue = references_of(descs, scope, *schema, json::value(patch), &whole, owner_protocol, 0)) {
			return failure(cmd::codes::invalid_args, std::format("'{}' refuses: {} ({})", type, issue->path, issue->why));
		}
		return std::nullopt;
	}

	// Three finite numbers a float holds.
	std::optional<glm::vec3> vec3_of(const json::value* value)
	{
		if (!value || !value->is_array() || value->as_array().size() != 3) return std::nullopt;
		glm::vec3 out{};
		for (std::size_t i = 0; i < 3; ++i) {
			const json::value& item = value->as_array()[i];
			double number = 0.0;
			if (item.is_double()) number = item.as_double();
			else if (item.is_int64()) number = static_cast<double>(item.as_int64());
			else if (item.is_uint64()) number = static_cast<double>(item.as_uint64());
			else return std::nullopt;
			if (!std::isfinite(number) || std::abs(number) > FLT_MAX) return std::nullopt;
			out[static_cast<glm::length_t>(i)] = static_cast<float>(number);
		}
		return out;
	}

	// The desc type of a component: its own, else the type of the desc it references (`"key": "<tag>"`; in the object
	// form the key is the type), as the assembler spawns it. Unlike
	// the inspector, which draws every frame and takes the type once the desc is there, a command waits for it: its
	// answer must not depend on whether a load has finished yet.
	std::string type_of(const scn::prefab_desc::prefab_comp_node& component)
	{
		if (!component.type_name.empty()) return component.type_name;
		if (!component.parent_desc.is_valid()) return {};
		component.parent_desc.wait();
		return component.parent_desc.is_ready() ? std::string(component.parent_desc->get_type()) : std::string{};
	}

	constexpr std::size_t max_name_bytes = 256;

	std::optional<cmd::result> check_name(std::string_view name)
	{
		if (name.empty() || name.size() > max_name_bytes) {
			return failure(cmd::codes::invalid_args, std::format("a name is 1 to {} bytes", max_name_bytes));
		}
		if (std::ranges::any_of(name, [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7f; })) {
			return failure(cmd::codes::invalid_args, "a name has no control characters");
		}
		return std::nullopt;
	}

	// "__" keys belong to the desc format (__type, __parent).
	std::optional<cmd::result> check_component_key(std::string_view key)
	{
		if (key.empty() || key.starts_with("__")) {
			return failure(cmd::codes::invalid_args, std::format("'{}' is not a component key: empty or starting with \"__\"", key));
		}
		return std::nullopt;
	}

	// At most `bytes` of `text`, cut before a UTF-8 continuation byte.
	std::string_view utf8_prefix(std::string_view text, std::size_t bytes)
	{
		if (text.size() <= bytes) return text;
		while (bytes > 0 && (static_cast<unsigned char>(text[bytes]) & 0xC0) == 0x80) --bytes;
		return text.substr(0, bytes);
	}

	// name + suffix, then name + suffix + _1, _2, ... : the first that no sibling has (as scene_editor names a copy),
	// `name` shortened so the result stays a valid name.
	std::string unique_name(const std::vector<prefab_node>& siblings, std::string_view name, std::string_view suffix)
	{
		const auto taken = [&](const std::string& candidate) {
			return std::ranges::any_of(siblings, [&](const prefab_node& n) { return n.name == candidate; });
		};
		for (int i = 0;; ++i) {
			const std::string tail = i == 0 ? std::string(suffix) : std::format("{}_{}", suffix, i);
			std::string candidate = std::string(utf8_prefix(name, max_name_bytes - tail.size())) + tail;
			if (!taken(candidate)) return candidate;
		}
	}

	json::object ref_json(const std::string& world, std::span<const std::uint64_t> path)
	{
		json::array ids;
		ids.reserve(path.size());
		for (const std::uint64_t id : path) ids.emplace_back(json::string(desc::format_node_id(id)));
		return json::object{ { "context", json::string(world) }, { "path", std::move(ids) } };
	}

	// The node at `path` below the root of `world`, the root for an empty path.
	prefab_node* node_at(prefab_node& root, std::span<const std::uint64_t> path)
	{
		prefab_node* node = &root;
		for (const std::uint64_t id : path) {
			const auto it = std::ranges::find(node->children, id, &prefab_node::node_id);
			if (it == node->children.end()) return nullptr;
			node = &*it;
		}
		return node;
	}

	std::size_t index_arg(const json::object& args, std::size_t size)
	{
		const json::value* index = args.if_contains("index");
		const auto number = index ? cmd::json_schema::integer_of(*index) : std::nullopt;
		if (!number || *number < 0) return size;
		return std::min(static_cast<std::size_t>(*number), size);
	}

	struct context
	{
		edt::scene_command_sources sources;

		// The edit runs only when the caller may edit now. `apply` checks everything first and calls `changing()` right
		// before it changes the worlds: nothing undoes what it did when it fails after that, so after changing() it
		// does not fail. A commit follows a change; an edit that leaves the scene as it is commits nothing and says
		// `unchanged` (the generation stays).
		using edit_fn = std::function<cmd::result(edt::scene_document&, const json::object& args, json::object& out,
			const std::function<void()>& changing)>;

		cmd::result run(const cmd::call& call, std::string_view label, const edit_fn& apply, bool keeps_selection = false)
		{
			const json::object& args = call.args.as_object();
			edt::scene_document& scene = edt::scene_of(sources.documents);
			if (const json::value* document = args.if_contains("document")) {
				const auto id = cmd::json_schema::integer_of(*document);
				if (!id || static_cast<std::uint64_t>(*id) != scene.id()) {
					return failure(cmd::codes::not_found, "document is not the scene");
				}
			}
			if (scene.edits_locked()) {
				return failure(cmd::codes::busy, "the scene is playing: stop play first");
			}
			if (call.from.kind == cmd::origin_kind::agent && sources.gesture_active && sources.gesture_active()) {
				return failure(cmd::codes::busy, "a person is in the middle of an edit; call again when it ends");
			}
			std::uint64_t expected = call.expected_generation;
			if (const json::value* given = args.if_contains("expected_generation")) {
				const auto number = cmd::json_schema::integer_of(*given);
				if (!number || *number < 0) return failure(cmd::codes::invalid_args, "expected_generation is a generation number");
				// 0: not given.
				if (*number != 0) expected = static_cast<std::uint64_t>(*number);
			}
			if (expected != 0 && expected != scene.generation()) {
				cmd::result stale = failure(cmd::codes::stale,
					std::format("the scene is at generation {}, not {}: read it again", scene.generation(), expected));
				stale.value = json::object{ { "generation", scene.generation() } };
				return stale;
			}

			edt::edit_origin_scope origin(scene, call.from);
			bool changed = false;
			json::object out;
			cmd::result outcome = apply(scene, args, out, [&] {
				if (!changed) {
					// The panels point into the nodes that are about to move; an edit of a world's systems moves none.
					if (!keeps_selection) {
						scene.about_to_change();
						if (sources.selection.has_selection()) sources.selection.clear();
					}
					changed = true;
				}
			});
			if (!outcome.ok) return outcome;
			if (changed) scene.commit(label);
			else out["unchanged"] = true;
			out["generation"] = scene.generation();
			return cmd::result::success(std::move(out));
		}

		// A node of the edited desc, not of a prefab's content.
		static std::optional<cmd::result> own_node(const mutable_location& at)
		{
			if (!at.target.empty()) return failure(cmd::codes::failed, std::string(inside_instance));
			return std::nullopt;
		}

		bool locate(edt::scene_document& scene, const json::value& ref, mutable_location& at, cmd::result& error) const
		{
			if (!edt::scene_ref::locate(scene, ref, at, error)) return false;
			if (at.target.empty()) return true;
			if (scn::ecs_assembler* assembler = sources.services.assembler()) {
				if (const auto missing = edt::override_edit::missing_prefab_on(*assembler, *at.owner, at.target, scene.world_tag(at.world))) {
					error = missing->loading
						? failure(cmd::codes::busy, std::format("'{}' is still loading: call again", missing->file))
						: failure(cmd::codes::failed, std::format("'{}' did not load: nothing below this node can be addressed", missing->file));
					return false;
				}
			}
			// A path past a plain node leads nowhere: only an instance has content of its own below it.
			if (!edt::override_edit::referenced_prefab(*at.owner)) {
				error = failure(cmd::codes::not_found, "no node at that path");
				return false;
			}
			return true;
		}

		std::optional<cmd::result> check_type(const std::string& type) const
		{
			const desc::desc_system* descs = sources.services.descs();
			if (!descs || !descs->is_registered(type)) {
				return failure(cmd::codes::invalid_args, std::format("no desc type '{}'", type));
			}
			return std::nullopt;
		}

		// Where the call's references look a guid up. Only an agent's call waits for the asset index (as for a gesture): a
		// person's or a test's guid is judged against what the index holds now.
		reference_scope references_for(const cmd::call& call) const
		{
			std::optional<std::string> wait;
			if (call.from.kind == cmd::origin_kind::agent && sources.asset_index_wait) wait = sources.asset_index_wait();
			return reference_scope{ wait ? nullptr : sources.services.resources(), std::move(wait) };
		}

		// A component of `type` with `fields`, checked against the type.
		std::optional<cmd::result> make_component(const std::string& type, const json::object& fields,
			std::string_view owner_protocol, reference_scope& scope, scn::prefab_desc::prefab_comp_node& out) const
		{
			if (auto bad = check_type(type)) return bad;
			json::object kept = fields;
			strip_nulls(kept);
			if (!kept.empty()) {
				if (auto bad = check_fields(*sources.services.descs(), scope, type, kept, kept, owner_protocol)) return bad;
			}
			out.type_name = type;
			out.overrides = std::move(kept);
			return std::nullopt;
		}
	};

	// ---- scene.node.* -----------------------------------------------------------------------------------------

	using changing_fn = std::function<void()>;

	// The node scene.node.create and shape.add_base make; `position`, `rotation` and `scale` (when given) are the node's own transform.
	cmd::result create_node(context& ctx, const cmd::call& call, edt::scene_document& scene, const json::object& args, json::object& out,
		const changing_fn& changing)
	{
		mutable_location parent;
		cmd::result error;
		if (!ctx.locate(scene, args.at("parent"), parent, error)) return error;
		if (auto bad = context::own_node(parent)) return *bad;

		prefab_node node;
		node.node_id = desc::new_node_id();
		const json::value* name = args.if_contains("name");
		node.name = name ? std::string(name->as_string()) : std::string("Entity");
		if (auto bad = check_name(node.name)) return *bad;
		for (const char* transform_key : { "position", "rotation", "scale" }) {
			if (args.contains(transform_key) && !vec3_of(args.if_contains(transform_key))) {
				return failure(cmd::codes::invalid_args, std::format("{} is [x, y, z]", transform_key));
			}
		}
		if (const auto position = vec3_of(args.if_contains("position"))) node.position = *position;
		if (const auto rotation = vec3_of(args.if_contains("rotation"))) node.rotation = *rotation;
		if (const auto scale = vec3_of(args.if_contains("scale"))) node.scale = *scale;
		node.has_transform = args.contains("position") || args.contains("rotation") || args.contains("scale");
		reference_scope scope = ctx.references_for(call);
		if (const json::value* components = args.if_contains("components")) {
			for (const auto& [key, spec] : components->as_object()) {
				if (auto bad = check_component_key(key)) return *bad;
				const json::object* object = spec.if_object();
				const json::value* type = object ? object->if_contains("type") : nullptr;
				const json::value* fields = object ? object->if_contains("fields") : nullptr;
				if (!type || !type->is_string() || (fields && !fields->is_object())) {
					return failure(cmd::codes::invalid_args, std::format("component '{}' is {{type: string, fields?: object}}", std::string_view(key)));
				}
				scn::prefab_desc::prefab_comp_node component;
				if (auto bad = ctx.make_component(std::string(type->as_string()),
						fields ? fields->as_object() : json::object{}, scene.level_tag.protocol(), scope, component)) {
					return *bad;
				}
				node.components[std::string(key)] = std::move(component);
			}
		}
		if (auto busy = held_back(scope)) return *busy;

		const std::uint64_t id = node.node_id;
		changing();
		auto& children = parent.owner->children;
		children.insert(children.begin() + static_cast<std::ptrdiff_t>(index_arg(args, children.size())), std::move(node));
		std::vector<std::uint64_t> path = parent.path;
		path.push_back(id);
		out["ref"] = ref_json(parent.world_name, path);
		return cmd::result::success();
	}

	cmd::result node_create(context& ctx, const cmd::call& call)
	{
		return ctx.run(call, "Create node", [&ctx, &call](edt::scene_document& scene, const json::object& args, json::object& out, const auto& changing) {
			return create_node(ctx, call, scene, args, out, changing);
		});
	}

	// A node with a mesh of one of the ready-made shapes (#746): the same creation as scene.node.create, with the mesh node's range
	// and the scale of the node filled in.
	cmd::result shape_add_base(context& ctx, const cmd::call& call)
	{
		return ctx.run(call, "Add shape", [&ctx, &call](edt::scene_document& scene, const json::object& args, json::object& out, const auto& changing) {
			const std::string shape_name(args.at("shape").as_string());
			const edt::mesh::base_shape* shape = edt::mesh::find_base_shape(shape_name);
			if (!shape) {
				std::string known;
				for (const edt::mesh::base_shape& each : edt::mesh::base_shapes()) {
					known += (known.empty() ? "" : ", ") + std::string(each.name);
				}
				return failure(cmd::codes::invalid_args, std::format("no base shape '{}': {}", shape_name.substr(0, 64), known));
			}
			if (const json::value* given = args.if_contains("scale")) {
				const std::optional<glm::vec3> scale = vec3_of(given);
				if (!scale) return failure(cmd::codes::invalid_args, "scale is [x, y, z]");
				if (std::string problem = edt::mesh::shape_scale_problem(*scale); !problem.empty()) return failure(cmd::codes::invalid_args, std::move(problem));
			}
			const edt::mesh::material_range range = edt::mesh::base_shape_range(*shape);
			json::object fields{ { "geometry", edt::mesh::base_shape_path(*shape) }, { "vx_begin", std::uint64_t{ range.vx_begin } }, { "vx_end", std::uint64_t{ range.vx_end } },
				{ "ind_begin", std::uint64_t{ range.ind_begin } }, { "ind_end", std::uint64_t{ range.ind_end } } };
			const json::value* material = args.if_contains("material");
			fields["material"] = material ? *material : json::value(edt::mesh::k_default_shape_material);

			json::object made;
			made["parent"] = args.at("parent");
			made["name"] = args.if_contains("name") ? args.at("name") : json::value(shape_name);
			if (const json::value* index = args.if_contains("index")) made["index"] = *index;
			if (const json::value* given = args.if_contains("scale")) made["scale"] = *given;
			if (const json::value* given = args.if_contains("position")) made["position"] = *given;
			made["components"] = json::object{ { "mesh", json::object{ { "type", "mesh_node_desc" }, { "fields", std::move(fields) } } } };
			return create_node(ctx, call, scene, made, out, changing);
		});
	}

	// The mesh nodes of a scene that draw `geometry`: a node's own components only, not what a prefab instance expands to.
	std::string geometry_key(std::string_view tag)
	{
		return std::string(tag.starts_with("res://") ? tag.substr(6) : tag);
	}

	bool draws_geometry(const prefab_node& node, const std::string& wanted, const json::object* range, bool* needs_change)
	{
		bool found = false;
		for (const auto& [key, component] : node.components) {
			if (component.type_name != "mesh_node_desc") continue;
			const json::value* geometry = component.overrides.if_contains("geometry");
			if (!geometry || !geometry->is_string() || geometry_key(std::string_view(geometry->as_string())) != wanted) continue;
			found = true;
			if (!range) continue;
			for (const auto& [field, value] : *range) {
				const json::value* held = component.overrides.if_contains(field);
				// A field a node leaves out reads as 0.
				const std::int64_t held_number = held ? cmd::json_schema::integer_of(*held).value_or(-1) : 0;
				if (held_number != static_cast<std::int64_t>(value.as_uint64())) *needs_change = true;
			}
		}
		return found;
	}

	std::size_t retarget_nodes(prefab_node& node, const std::string& wanted, const json::object& range)
	{
		std::size_t updated = 0;
		bool needs_change = false;
		if (draws_geometry(node, wanted, &range, &needs_change) && needs_change) {
			for (auto& [key, component] : node.components) {
				if (component.type_name != "mesh_node_desc") continue;
				const json::value* geometry = component.overrides.if_contains("geometry");
				if (!geometry || !geometry->is_string() || geometry_key(std::string_view(geometry->as_string())) != wanted) continue;
				for (const auto& [field, value] : range) component.overrides[field] = value;
			}
			++updated;
		}
		for (prefab_node& child : node.children) updated += retarget_nodes(child, wanted, range);
		return updated;
	}

	std::size_t count_stale_nodes(const prefab_node& node, const std::string& wanted, const json::object& range)
	{
		std::size_t stale = 0;
		bool needs_change = false;
		if (draws_geometry(node, wanted, &range, &needs_change) && needs_change) ++stale;
		for (const prefab_node& child : node.children) stale += count_stale_nodes(child, wanted, range);
		return stale;
	}

	// shape.update_nodes (#746): after a shape was rebuilt, every mesh node of the scene that draws its geometry takes the new range.
	cmd::result shape_update_nodes(context& ctx, const cmd::call& call)
	{
		cmd::result result = ctx.run(call, "Rebuild shape", [](edt::scene_document& scene, const json::object& args, json::object& out, const auto& changing) {
			const json::value* geometry = args.if_contains("geometry");
			if (!geometry || !geometry->is_string()) return failure(cmd::codes::invalid_args, "geometry is a res:// tag");
			const std::string wanted = geometry_key(std::string_view(geometry->as_string()));
			json::object range;
			for (const char* field : { "vx_begin", "vx_end", "ind_begin", "ind_end" }) {
				const json::value* given = args.if_contains(field);
				const auto number = given ? cmd::json_schema::integer_of(*given) : std::nullopt;
				if (!number || *number < 0) return failure(cmd::codes::invalid_args, std::format("{} is a whole number of at least 0", field));
				range[field] = static_cast<std::uint64_t>(*number);
			}
			std::size_t stale = 0;
			for (auto& world : scene.world_descs) stale += count_stale_nodes(world.get_root(), wanted, range);
			out["updated"] = stale;
			if (stale == 0) return cmd::result::success();
			changing();
			for (auto& world : scene.world_descs) retarget_nodes(world.get_root(), wanted, range);
			return cmd::result::success();
		});
		// The shape's files were written again and cannot be taken back: an undo would give the nodes their old range over the new mesh.
		const json::object* answer = result.ok ? result.value.if_object() : nullptr;
		const json::value* updated = answer ? answer->if_contains("updated") : nullptr;
		if (updated && updated->is_number() && updated->to_number<std::uint64_t>() > 0) {
			edt::scene_of(ctx.sources.documents).reset_history();
		}
		return result;
	}

	cmd::result node_delete(context& ctx, const cmd::call& call)
	{
		return ctx.run(call, "Delete node", [&ctx](edt::scene_document& scene, const json::object& args, json::object&, const auto& changing) {
			mutable_location at;
			cmd::result error;
			if (!ctx.locate(scene, args.at("ref"), at, error)) return error;
			if (auto bad = context::own_node(at)) return *bad;
			if (at.is_root) return failure(cmd::codes::invalid_args, "the root of a world cannot be deleted");

			prefab_node* parent = node_at(scene.world_descs[at.world].get_root(), std::span(at.path).first(at.path.size() - 1));
			ASSERT_MSG(parent, "the parent of a located node is gone");
			changing();
			std::erase_if(parent->children, [&](const prefab_node& n) { return n.node_id == at.path.back(); });
			return cmd::result::success();
		});
	}

	cmd::result node_duplicate(context& ctx, const cmd::call& call)
	{
		return ctx.run(call, "Duplicate node", [&ctx](edt::scene_document& scene, const json::object& args, json::object& out, const auto& changing) {
			mutable_location at;
			cmd::result error;
			if (!ctx.locate(scene, args.at("ref"), at, error)) return error;
			if (auto bad = context::own_node(at)) return *bad;
			if (at.is_root) return failure(cmd::codes::invalid_args, "the root of a world cannot be duplicated");

			prefab_node* parent = node_at(scene.world_descs[at.world].get_root(), std::span(at.path).first(at.path.size() - 1));
			ASSERT_MSG(parent, "the parent of a located node is gone");
			prefab_node copy = *at.owner;
			scn::regenerate_node_ids(copy);
			copy.name = unique_name(parent->children, copy.name, "_copy");
			const std::uint64_t id = copy.node_id;
			changing();
			auto& children = parent->children;
			const auto original = std::ranges::find(children, at.path.back(), &prefab_node::node_id);
			children.insert(original + 1, std::move(copy));
			// pop_back + push_back, not back() = id: GCC 15 -O2 cannot see the path is never empty here (-Warray-bounds).
			std::vector<std::uint64_t> path = at.path;
			path.pop_back();
			path.push_back(id);
			out["ref"] = ref_json(at.world_name, path);
			return cmd::result::success();
		});
	}

	cmd::result node_to_prefab(context& ctx, const cmd::call& call)
	{
		return ctx.run(call, "Create prefab from node (the file stays in the project)",
			[&ctx, &call](edt::scene_document& scene, const json::object& args, json::object& out, const auto& changing) {
			mutable_location at;
			cmd::result error;
			if (!ctx.locate(scene, args.at("ref"), at, error)) return error;
			if (!at.target.empty()) return failure(cmd::codes::failed, "the node is inside a prefab instance: it belongs to that prefab");
			if (at.is_root) return failure(cmd::codes::invalid_args, "the root of a world cannot become a prefab");
			const scn::ecs_assembler* assembler = ctx.sources.services.assembler();
			res::resource_system* resources = ctx.sources.services.resources();
			if (!ctx.sources.create_prefab || !assembler || !resources) return failure(cmd::codes::failed, "no project is open");
			std::string why = edt::prefab_from_node::refusal(*assembler, *at.owner, ctx.sources.prefab_nesting_limit);
			const auto world = std::ranges::find(scene.world_names, at.world_name);
			if (why.empty() && world != scene.world_names.end()) {
				const auto index = static_cast<std::size_t>(world - scene.world_names.begin());
				why = edt::prefab_from_node::outer_record_refusal(scene.world_descs[index].get_root(), at.path);
			}
			if (!why.empty()) return failure(cmd::codes::invalid_args, std::move(why));

			const json::value* folder = args.if_contains("folder");
			const edt::document_creation made = ctx.sources.create_prefab(folder ? std::string_view(folder->as_string()) : std::string_view{},
				std::string_view(args.at("name").as_string()), edt::prefab_from_node::content_of(*at.owner), call);
			if (!made.ok()) return failure(made.busy ? cmd::codes::busy : cmd::codes::invalid_args, made.error);
			auto prefab = resources->require_sync<desc::desc_base>(made.tag);
			if (!prefab.is_ready()) {
				return failure(cmd::codes::failed, std::format("'{}' was written and does not load: the scene is as it was", made.tag.view()));
			}

			std::string key{ made.tag.pure_name() };
			key.resize(std::min(key.size(), key.find('.')));
			prefab_node instance = edt::prefab_from_node::instance_of(*at.owner, std::move(prefab), key);
			changing();
			*at.owner = std::move(instance);
			out["ref"] = ref_json(at.world_name, at.path);
			out["tag"] = std::string(made.tag.view());
			out["message"] = std::format("'{}' was made; an undo brings the node back, the file stays in the project", made.tag.view());
			return cmd::result::success();
		});
	}

	cmd::result node_reparent(context& ctx, const cmd::call& call)
	{
		return ctx.run(call, "Reparent node", [&ctx](edt::scene_document& scene, const json::object& args, json::object& out, const auto& changing) {
			mutable_location at;
			mutable_location parent;
			cmd::result error;
			if (!ctx.locate(scene, args.at("ref"), at, error) || !ctx.locate(scene, args.at("parent"), parent, error)) return error;
			if (auto bad = context::own_node(at)) return *bad;
			if (auto bad = context::own_node(parent)) return *bad;
			if (at.is_root) return failure(cmd::codes::invalid_args, "the root of a world cannot be moved");
			if (at.world != parent.world) return failure(cmd::codes::invalid_args, "a node moves within its world only");
			if (parent.path.size() >= at.path.size() && std::equal(at.path.begin(), at.path.end(), parent.path.begin())) {
				return failure(cmd::codes::invalid_args, "a node cannot move under itself");
			}

			prefab_node& root = scene.world_descs[at.world].get_root();
			prefab_node* old_parent = node_at(root, std::span(at.path).first(at.path.size() - 1));
			ASSERT_MSG(old_parent, "the parent of a located node is gone");
			std::vector<std::uint64_t> path = parent.path;
			path.push_back(at.path.back());
			out["ref"] = ref_json(at.world_name, path);
			const auto it = std::ranges::find(old_parent->children, at.path.back(), &prefab_node::node_id);
			const auto current = static_cast<std::size_t>(it - old_parent->children.begin());
			if (old_parent == parent.owner && index_arg(args, old_parent->children.size() - 1) == current) {
				return cmd::result::success(); // already there
			}
			changing();
			prefab_node moved = std::move(*it);
			old_parent->children.erase(it);
			// Found again: taking the node out may have moved the new parent in memory.
			prefab_node* new_parent = node_at(root, parent.path);
			ASSERT_MSG(new_parent, "the new parent is gone");
			auto& children = new_parent->children;
			children.insert(children.begin() + static_cast<std::ptrdiff_t>(index_arg(args, children.size())), std::move(moved));
			return cmd::result::success();
		});
	}

	cmd::result node_rename(context& ctx, const cmd::call& call)
	{
		return ctx.run(call, "Rename node", [&ctx](edt::scene_document& scene, const json::object& args, json::object&, const auto& changing) {
			mutable_location at;
			cmd::result error;
			if (!ctx.locate(scene, args.at("ref"), at, error)) return error;
			if (auto bad = context::own_node(at)) return *bad;
			if (at.is_root) return failure(cmd::codes::invalid_args, "the root of a world is named by the level");

			std::string name(args.at("name").as_string());
			if (auto bad = check_name(name)) return *bad;
			if (name == at.owner->name) return cmd::result::success();
			changing();
			at.owner->name = std::move(name);
			return cmd::result::success();
		});
	}

	// ---- component.* --------------------------------------------------------------------------------------------

	cmd::result component_add(context& ctx, const cmd::call& call)
	{
		return ctx.run(call, "Add component", [&ctx, &call](edt::scene_document& scene, const json::object& args, json::object&, const auto& changing) {
			mutable_location at;
			cmd::result error;
			if (!ctx.locate(scene, args.at("ref"), at, error)) return error;
			if (auto bad = context::own_node(at)) return *bad;

			const std::string key(args.at("key").as_string());
			if (auto bad = check_component_key(key)) return *bad;
			if (at.owner->components.contains(key)) {
				return failure(cmd::codes::invalid_args, std::format("the node already has a component '{}'", key));
			}
			const json::value* fields = args.if_contains("fields");
			scn::prefab_desc::prefab_comp_node component;
			reference_scope scope = ctx.references_for(call);
			if (auto bad = ctx.make_component(std::string(args.at("type").as_string()), fields ? fields->as_object() : json::object{}, scene.level_tag.protocol(), scope,
					component)) {
				return *bad;
			}
			if (auto busy = held_back(scope)) return *busy;
			changing();
			at.owner->components[key] = std::move(component);
			return cmd::result::success();
		});
	}

	cmd::result component_remove(context& ctx, const cmd::call& call)
	{
		return ctx.run(call, "Remove component", [&ctx](edt::scene_document& scene, const json::object& args, json::object&, const auto& changing) {
			mutable_location at;
			cmd::result error;
			if (!ctx.locate(scene, args.at("ref"), at, error)) return error;
			if (auto bad = context::own_node(at)) return *bad;

			const std::string key(args.at("key").as_string());
			if (!at.owner->components.contains(key)) {
				return failure(cmd::codes::not_found, std::format("the node has no component '{}'", key));
			}
			changing();
			at.owner->components.erase(key);
			return cmd::result::success();
		});
	}

	cmd::result component_set(context& ctx, const cmd::call& call)
	{
		return ctx.run(call, "Edit component", [&ctx, &call](edt::scene_document& scene, const json::object& args, json::object&, const auto& changing) {
			mutable_location at;
			cmd::result error;
			if (!ctx.locate(scene, args.at("ref"), at, error)) return error;
			const std::string key(args.at("key").as_string());
			const json::object& patch = args.at("patch").as_object();
			const desc::desc_system* descs = ctx.sources.services.descs();
			if (!descs) return failure(cmd::codes::failed, "no desc system");

			if (at.target.empty()) {
				const auto component = at.owner->components.find(key);
				if (component == at.owner->components.end()) {
					return failure(cmd::codes::not_found, std::format("the node has no component '{}'", key));
				}
				json::object edited = patched_fields(*descs, type_of(component->second), component->second.overrides, patch);
				reference_scope scope = ctx.references_for(call);
				if (auto bad = check_fields(*descs, scope, type_of(component->second), patch, edited, scene.level_tag.protocol())) return *bad;
				if (auto busy = held_back(scope)) return *busy;
				if (edited == component->second.overrides) return cmd::result::success();
				changing();
				component->second.overrides = std::move(edited);
				return cmd::result::success();
			}

			// A node of the prefab's content: the edit becomes override records on the instance.
			scn::ecs_assembler* assembler = ctx.sources.services.assembler();
			if (!assembler) return failure(cmd::codes::failed, "no assembler to expand the prefab instance");
			const auto base = edt::override_edit::find_base_node(*assembler, *at.owner, at.target, scene.world_tag(at.world));
			if (!base) return failure(cmd::codes::not_found, "no node at that path inside the instance");
			const auto component = base->components.find(key);
			if (component == base->components.end()) {
				return failure(cmd::codes::not_found, std::format("the node has no component '{}'", key));
			}
			const json::object base_json = edt::override_edit::component_json(component->second);
			const json::object effective = edt::override_edit::effective_component(*at.owner, at.target, key, base_json);
			json::object edited = patched_fields(*descs, type_of(component->second), effective, patch);
			reference_scope scope = ctx.references_for(call);
			if (auto bad = check_fields(*descs, scope, type_of(component->second), patch, edited, scene.level_tag.protocol())) return *bad;
			if (auto busy = held_back(scope)) return *busy;
			if (edited == effective) return cmd::result::success();
			changing();
			edt::override_edit::write_component(*at.owner, at.target, key, base_json, edited, descs, descs->find_schema(type_of(component->second)));
			return cmd::result::success();
		});
	}

	// The clip of the node's player, set in the component that holds it; a node without one (a model played by its clip
	// collection) gets a player of its own.
	cmd::result player_set_clip(context& ctx, const cmd::call& call)
	{
		const json::object& args = call.args.as_object();
		mutable_location at;
		cmd::result error;
		edt::scene_document& scene = edt::scene_of(ctx.sources.documents);
		if (!ctx.locate(scene, args.at("ref"), at, error)) return error;
		const std::string_view player = scn::timeline_player_desc::__type;
		std::string key;
		if (at.target.empty()) {
			for (const auto& [name, component] : at.owner->components) {
				if (type_of(component) == player) key = name;
			}
		} else {
			scn::ecs_assembler* assembler = ctx.sources.services.assembler();
			if (!assembler) return failure(cmd::codes::failed, "no assembler to expand the prefab instance");
			const auto base = edt::override_edit::find_base_node(*assembler, *at.owner, at.target,
				scene.world_tag(at.world));
			if (!base) return failure(cmd::codes::not_found, "no node at that path inside the instance");
			for (const auto& [name, component] : base->components) {
				if (type_of(component) == player) key = name;
			}
			if (key.empty()) return failure(cmd::codes::not_found, "the node has no timeline player: add one in the prefab");
		}

		cmd::call inner = call;
		if (!key.empty()) {
			inner.args = json::object{ { "ref", args.at("ref") }, { "key", key }, { "patch", json::object{ { "clip", args.at("clip") } } } };
			return component_set(ctx, inner);
		}
		key = "timeline_player";
		for (int number = 2; at.owner->components.contains(key); ++number) key = std::format("timeline_player_{}", number);
		inner.args = json::object{ { "ref", args.at("ref") }, { "key", key }, { "type", player }, { "fields", json::object{ { "clip", args.at("clip") } } } };
		return component_add(ctx, inner);
	}

	// ---- transform.set ----------------------------------------------------------------------------------------

	cmd::result transform_set(context& ctx, const cmd::call& call)
	{
		return ctx.run(call, "Move node", [&ctx](edt::scene_document& scene, const json::object& args, json::object&, const auto& changing) {
			mutable_location at;
			cmd::result error;
			if (!ctx.locate(scene, args.at("ref"), at, error)) return error;
			const auto position = vec3_of(args.if_contains("position"));
			const auto rotation = vec3_of(args.if_contains("rotation"));
			const auto scale = vec3_of(args.if_contains("scale"));
			for (const char* name : { "position", "rotation", "scale" }) {
				if (args.contains(name) && !vec3_of(args.if_contains(name))) {
					return failure(cmd::codes::invalid_args, std::format("{} is [x, y, z]", name));
				}
			}
			if (!position && !rotation && !scale) return failure(cmd::codes::invalid_args, "nothing to set: give position, rotation or scale");

			if (at.target.empty()) {
				prefab_node& node = *at.owner;
				const glm::vec3 to_position = position.value_or(node.position);
				const glm::vec3 to_rotation = rotation.value_or(node.rotation);
				const glm::vec3 to_scale = scale.value_or(node.scale);
				if (node.has_transform && to_position == node.position && to_rotation == node.rotation && to_scale == node.scale) {
					return cmd::result::success();
				}
				changing();
				node.position = to_position;
				node.rotation = to_rotation;
				node.scale = to_scale;
				node.has_transform = true;
				return cmd::result::success();
			}

			scn::ecs_assembler* assembler = ctx.sources.services.assembler();
			if (!assembler) return failure(cmd::codes::failed, "no assembler to expand the prefab instance");
			const auto base = edt::override_edit::find_base_node(*assembler, *at.owner, at.target, scene.world_tag(at.world));
			if (!base) return failure(cmd::codes::not_found, "no node at that path inside the instance");
			glm::vec3 pos{};
			glm::vec3 rot{};
			glm::vec3 scl{ 1.0f };
			edt::override_edit::effective_transform(*at.owner, at.target, *base, pos, rot, scl);
			if (position.value_or(pos) == pos && rotation.value_or(rot) == rot && scale.value_or(scl) == scl) {
				return cmd::result::success();
			}
			changing();
			edt::override_edit::write_transform(*at.owner, at.target, *base,
				position.value_or(pos), rotation.value_or(rot), scale.value_or(scl));
			return cmd::result::success();
		});
	}

	// ---- world.systems.* ----------------------------------------------------------------------------------------

	// The world named by `world`, else the active one.
	scn::world_desc* world_of(edt::scene_document& scene, const json::object& args, cmd::result& error)
	{
		std::string wanted;
		if (const json::value* given = args.if_contains("world")) {
			wanted = std::string(given->as_string());
		} else if (const std::string* active = scene.active_world_name()) {
			wanted = *active;
		} else {
			error = failure(cmd::codes::not_found, "the scene has no world");
			return nullptr;
		}
		const std::size_t count = std::min(scene.world_names.size(), scene.world_descs.size());
		for (std::size_t i = 0; i < count; ++i) {
			if (scene.world_names[i] == wanted) return &scene.world_descs[i];
		}
		std::string names;
		for (std::size_t i = 0; i < count; ++i) names += (i ? ", " : "") + scene.world_names[i];
		error = failure(cmd::codes::not_found, std::format("no world '{}' (the worlds: {})", wanted, names));
		return nullptr;
	}

	// The registered system names a message can hold (at most 60), as "a, b, c".
	std::string registered_names(const ecs::system_factory* factory)
	{
		if (!factory) return "none";
		const std::vector<std::string> names = factory->registry().names();
		std::string text;
		for (std::size_t i = 0; i < names.size() && i < 60; ++i) text += (i ? ", " : "") + names[i];
		if (names.size() > 60) text += std::format(", ... ({} more)", names.size() - 60);
		return text.empty() ? "none" : text;
	}

	json::array names_json(const std::vector<std::string>& names)
	{
		json::array out;
		out.reserve(names.size());
		for (const std::string& name : names) out.emplace_back(json::string(name));
		return out;
	}

	std::string system_arg(const json::object& args)
	{
		return std::string(args.at("system").as_string());
	}

	cmd::result world_systems_list(context& ctx, const cmd::call& call)
	{
		const json::object& args = call.args.as_object();
		edt::scene_document& scene = edt::scene_of(ctx.sources.documents);
		cmd::result error;
		scn::world_desc* world = world_of(scene, args, error);
		if (!world) return error;
		const ecs::system_factory* factory = ctx.sources.services.sfactory();
		json::array listed;
		for (const std::string& name : world->get_systems()) {
			const ecs::system_entry* entry = factory ? factory->registry().find(name) : nullptr;
			json::object item{ { "name", json::string(name) }, { "known", entry != nullptr } };
			if (entry) {
				item["phase"] = json::string(entry->desc.phase.name());
				item["run_in_edit"] = entry->desc.run_in_edit;
			}
			listed.push_back(std::move(item));
		}
		json::array available;
		if (factory) {
			for (const std::string& name : factory->registry().names()) {
				if (std::ranges::find(world->get_systems(), name) != world->get_systems().end()) continue;
				const ecs::system_entry* entry = factory->registry().find(name);
				available.push_back(json::object{ { "name", json::string(name) }, { "phase", json::string(entry->desc.phase.name()) },
					{ "run_in_edit", entry->desc.run_in_edit } });
			}
		}
		return cmd::result::success(json::object{ { "world", json::string(world->get_name()) }, { "generation", scene.generation() },
			{ "systems", std::move(listed) }, { "available", std::move(available) } });
	}

	cmd::result world_systems_add(context& ctx, const cmd::call& call)
	{
		return ctx.run(call, "Add world system", [&ctx](edt::scene_document& scene, const json::object& args, json::object& out, const auto& changing) {
			cmd::result error;
			scn::world_desc* world = world_of(scene, args, error);
			if (!world) return error;
			const std::string name = system_arg(args);
			const ecs::system_factory* factory = ctx.sources.services.sfactory();
			if (!factory || !factory->registry().find(name)) {
				return failure(cmd::codes::invalid_args, std::format("no system '{}' is registered (the registered systems: {})", name, registered_names(factory)));
			}
			std::vector<std::string> systems = world->get_systems();
			if (std::ranges::find(systems, name) != systems.end()) {
				return failure(cmd::codes::invalid_args, std::format("'{}' is already in the systems of this world", name));
			}
			const std::size_t at = index_arg(args, systems.size());
			systems.insert(systems.begin() + static_cast<std::ptrdiff_t>(at), name);
			changing();
			world->set_systems(systems);
			out["systems"] = names_json(world->get_systems());
			return cmd::result::success();
		}, true);
	}

	cmd::result world_systems_remove(context& ctx, const cmd::call& call)
	{
		return ctx.run(call, "Remove world system", [](edt::scene_document& scene, const json::object& args, json::object& out, const auto& changing) {
			cmd::result error;
			scn::world_desc* world = world_of(scene, args, error);
			if (!world) return error;
			const std::string name = system_arg(args);
			std::vector<std::string> systems = world->get_systems();
			const auto found = std::ranges::find(systems, name);
			if (found == systems.end()) {
				std::string current;
				for (std::size_t i = 0; i < systems.size() && i < 60; ++i) current += (i ? ", " : "") + systems[i];
				return failure(cmd::codes::not_found, std::format("'{}' is not in the systems of this world (they are: {})", name, current.empty() ? "none" : current));
			}
			systems.erase(found);
			changing();
			world->set_systems(systems);
			out["systems"] = names_json(world->get_systems());
			return cmd::result::success();
		}, true);
	}

	cmd::result world_systems_move(context& ctx, const cmd::call& call)
	{
		return ctx.run(call, "Move world system", [](edt::scene_document& scene, const json::object& args, json::object& out, const auto& changing) {
			cmd::result error;
			scn::world_desc* world = world_of(scene, args, error);
			if (!world) return error;
			const std::string name = system_arg(args);
			std::vector<std::string> systems = world->get_systems();
			const auto found = std::ranges::find(systems, name);
			if (found == systems.end()) {
				return failure(cmd::codes::not_found, std::format("'{}' is not in the systems of this world", name));
			}
			const auto target = cmd::json_schema::integer_of(args.at("to"));
			if (!target || *target < 0 || static_cast<std::size_t>(*target) >= systems.size()) {
				return failure(cmd::codes::invalid_args, std::format("`to` is a place 0..{} in the list of this world", systems.size() - 1));
			}
			const std::size_t from = static_cast<std::size_t>(found - systems.begin());
			const std::size_t to = static_cast<std::size_t>(*target);
			out["systems"] = names_json(systems);
			if (from == to) return cmd::result::success();
			std::string moved = std::move(systems[from]);
			systems.erase(systems.begin() + static_cast<std::ptrdiff_t>(from));
			systems.insert(systems.begin() + static_cast<std::ptrdiff_t>(to), std::move(moved));
			changing();
			world->set_systems(systems);
			out["systems"] = names_json(world->get_systems());
			return cmd::result::success();
		}, true);
	}

	// ---- timeline.preview --------------------------------------------------------------------------------------

	// Not an edit of the document: the player's `preview` lives only in the live world, so there is no commit, no undo step
	// and the level stays as clean as it was (EPIC-83 section 9.1).
	cmd::result timeline_preview(context& ctx, const cmd::call& call)
	{
		const json::object& args = call.args.as_object();
		edt::scene_document& scene = edt::scene_of(ctx.sources.documents);
		if (scene.edits_locked()) {
			return failure(cmd::codes::busy, "the scene is playing: timeline.preview works in Edit only, stop play first");
		}
		// A pose put under a drag in progress would be written into the level when it is let go.
		if (call.from.kind == cmd::origin_kind::agent && ctx.sources.gesture_active && ctx.sources.gesture_active()) {
			return failure(cmd::codes::busy, "a person is in the middle of an edit; call again when it ends");
		}
		edt::scene_ref::location<const prefab_node> at;
		cmd::result error;
		if (!edt::scene_ref::locate(std::as_const(scene), args.at("ref"), at, error)) return error;
		const edt::live_player found = edt::find_live_player(ctx.sources.services, at.world_name, at.path);
		if (!found.player) {
			return failure(cmd::codes::not_found, "the node has no timeline player in the live world (add a timeline_player_desc component)");
		}
		const bool on = args.at("on").as_bool();
		std::optional<double> at_time;
		if (const json::value* time = args.if_contains("time")) {
			const double value = time->to_number<double>();
			if (!on || !std::isfinite(value) || value < 0.0) {
				return failure(cmd::codes::invalid_args, "`time` goes with on: true and is a finite number of seconds, 0 or more");
			}
			at_time = value;
		}
		const scn::timeline_player_wrap wrap = found.player->wrap;
		res::tag clip = edt::own_clip_of(*found.registry, found.entity, *found.player);
		const json::value* asked = args.if_contains("clip");
		if (asked) {
			const std::string_view text = asked->as_string();
			if (!on || !text.starts_with("res://")) {
				return failure(cmd::codes::invalid_args, "`clip` goes with on: true and is the res:// tag of a .anim.desc");
			}
			clip = res::tag{ text };
		}
		if (on && !found.runs_timeline) {
			return failure(cmd::codes::failed, std::format("world '{}' does not run scn::timeline: add it (and scn::timeline_trs) to the "
				"world's systems, nothing would play", at.world_name));
		}
		if (at_time || asked) {
			res::resource_system* resources = ctx.sources.services.resources();
			const auto handle = resources && clip.is_valid() ? resources->require_sync<scn::timeline_desc>(clip) : res::res_handle<scn::timeline_desc>{};
			const auto timeline = handle.get();
			if (!timeline) {
				return failure(cmd::codes::failed, std::format("the clip '{}' did not load: there is nothing of it to show", clip.view()));
			}
			if (at_time) at_time = edt::held_time(scn::wrap_of(wrap, timeline->wrap), timeline->duration, *at_time);
		}
		// Every start plays the clip from its beginning with a binding of its own: a once clip that ended previews again. The
		// old binding is let go first (the world's replace signal), which puts back what it wrote.
		found.registry->patch<scn::timeline_player>(found.entity, [&](scn::timeline_player& player) {
			player.preview = on;
			if (!on) edt::put_own_clip_back(*found.registry, found.entity, player);
			if (on) {
				edt::show_preview_clip(*found.registry, found.entity, player, clip);
				player.time = 0.0;
				player.playing = true;
				player.paused = false;
				player.runtime.reset();
			}
		});
		if (!on) edt::drop_temporary_player(*found.registry, found.entity);
		if (at_time) {
			// A scrub: the paused player writes the pose of that time once and holds it, without events.
			scn::pause_timeline(*found.registry, found.entity);
			scn::seek_timeline(*found.registry, found.entity, *at_time);
		}
		return cmd::result::success(json::object{ { "preview", on } });
	}

	// ---- registration -----------------------------------------------------------------------------------------

	constexpr std::string_view common_args = R"("document":{"type":"integer","minimum":1,"description":"the scene document's id; default: the scene"},
		"expected_generation":{"type":"integer","minimum":0,"description":"the generation the edit was built on (from scene.query or an earlier edit); another one gives stale"})";

	std::string args_with(std::string_view properties, std::string_view required)
	{
		return std::format(R"({{"type":"object","properties":{{{},{}}},"required":[{}],"additionalProperties":false}})",
			properties, common_args, required);
	}

	constexpr std::string_view generation_result = R"({"type":"object","properties":{"generation":{"type":"integer"},
		"unchanged":{"type":"boolean","description":"the scene already was so: nothing was committed"}},"required":["generation"]})";
	constexpr std::string_view ref_result = R"({"type":"object","properties":{"generation":{"type":"integer"},"ref":@REF@,
		"unchanged":{"type":"boolean","description":"the scene already was so: nothing was committed"}},"required":["generation"]})";
	constexpr std::string_view prefab_result = R"({"type":"object","properties":{"generation":{"type":"integer"},"ref":@REF@,
		"tag":{"type":"string","description":"the new prefab file"},"message":{"type":"string"}},"required":["generation","ref","tag"]})";
	constexpr std::string_view systems_result = R"({"type":"object","properties":{"generation":{"type":"integer"},
		"systems":{"type":"array","items":{"type":"string"},"description":"the systems of the world now, in order"},
		"unchanged":{"type":"boolean","description":"the scene already was so: nothing was committed"}},"required":["generation"]})";
	constexpr std::string_view index_arg_schema = R"("index":{"type":"integer","minimum":0,"description":"place among the children; past the end (or none): last"})";
}

std::vector<edt::registration> edt::register_scene_commands(cmd::command_registry& commands, scene_command_sources sources)
{
	auto ctx = std::make_shared<context>(context{ std::move(sources) });
	std::vector<registration> out;
	const auto add = [&](std::string id, std::string summary, std::string args, std::string_view result,
		cmd::result (*body)(context&, const cmd::call&), bool as_tool = true) {
		cmd::command_desc desc;
		desc.id = std::move(id);
		desc.summary = std::move(summary);
		desc.args_schema = parse_schema(args);
		desc.result_schema = parse_schema(result);
		desc.mutates = true;
		desc.category = cmd::agent_category::scene_edit;
		desc.expose_as_tool = as_tool;
		desc.invoke = [ctx, body](const cmd::call& call) { return body(*ctx, call); };
		registration added = commands.add(std::move(desc));
		if (added.active()) out.push_back(std::move(added));
	};

	add("scene.node.create", "Create a node under `parent` (a ref; the world root: path []), with components {key: {type, fields?}}",
		args_with(std::string(R"("parent":@REF@,"name":{"type":"string","minLength":1},)") + std::string(index_arg_schema) + R"(,
			"position":{"type":"array","items":{"type":"number"}},"rotation":{"type":"array","items":{"type":"number"}},"scale":{"type":"array","items":{"type":"number"}},
			"components":{"type":"object","description":"{key: {type: desc type, fields?: object}}"})",
			R"("parent")"),
		ref_result, &node_create);
	add("shape.add_base", "Create a node under `parent` with a mesh of a ready-made unit shape (box, plane, sphere, cylinder, capsule_s, capsule_m, capsule_l: "
			"shapes/<shape>.geom.desc in the resources) and `scale` as its size; without `material` the engine's lit grey one; "
			"the same creation as scene.node.create",
		args_with(std::string(R"("parent":@REF@,"shape":{"type":"string","minLength":1},"name":{"type":"string","minLength":1},"scale":{"type":"array","items":{"type":"number"}},"position":{"type":"array","items":{"type":"number"}},)")
			+ std::string(R"("material":{"type":"string","description":"a material desc tag, res://..."},)") + std::string(index_arg_schema), R"("parent","shape")"),
		ref_result, &shape_add_base);
	add("shape.update_nodes", "(Not a tool: shape.rebuild calls it.) Give every mesh node of the scene that draws `geometry` (a res:// tag) the range vx_begin, vx_end, ind_begin, ind_end: what a rebuilt shape needs; "
			"one edit, `updated` counts the nodes changed",
		args_with(R"("geometry":{"type":"string","minLength":1},"vx_begin":{"type":"integer","minimum":0},"vx_end":{"type":"integer","minimum":0},"ind_begin":{"type":"integer","minimum":0},"ind_end":{"type":"integer","minimum":0})",
			R"("geometry","vx_begin","vx_end","ind_begin","ind_end")"),
		std::string_view(R"({"type":"object","properties":{"generation":{"type":"integer"},"updated":{"type":"integer"},"unchanged":{"type":"boolean"}},"required":["generation"]})"),
		&shape_update_nodes, false);
	add("scene.node.delete", "Delete a node with everything under it", args_with(R"("ref":@REF@)", R"("ref")"), generation_result, &node_delete);
	add("scene.node.duplicate", "Copy a node with everything under it right after it; the copy gets new ids",
		args_with(R"("ref":@REF@)", R"("ref")"), ref_result, &node_duplicate);
	add("prefab.create_from_node", "Write a node with everything under it into a new prefab file `<name>.prefab.desc` of `folder` (below res://; none: "
		"the root) and put an instance of it in the node's place, under the same ids. An undo brings the node back; the file stays. Refused for a "
		"node that is an instance already (prefab.create_variant) and for one whose components name nodes outside it",
		args_with(R"("ref":@REF@,"folder":{"type":"string"},"name":{"type":"string","minLength":1})", R"("ref","name")"), prefab_result, &node_to_prefab);
	add("scene.node.reparent", "Move a node under `parent` (same world) at `index` (default: last)",
		args_with(std::string(R"("ref":@REF@,"parent":@REF@,)") + std::string(index_arg_schema), R"("ref","parent")"), ref_result, &node_reparent);
	add("scene.node.rename", "Rename a node (names are for display: nodes are addressed by id)",
		args_with(R"("ref":@REF@,"name":{"type":"string","minLength":1})", R"("ref","name")"), generation_result, &node_rename);
	add("component.add", "Add a component of desc `type` under `key`, with `fields` checked against the type's schema. "
		"A reference with a guid is answered `busy` while the editor's asset index is still being built",
		args_with(R"("ref":@REF@,"key":{"type":"string","minLength":1},"type":{"type":"string","minLength":1},"fields":{"type":"object"})",
			R"("ref","key","type")"),
		generation_result, &component_add);
	add("component.remove", "Remove the component `key` of a node", args_with(R"("ref":@REF@,"key":{"type":"string","minLength":1})", R"("ref","key")"),
		generation_result, &component_remove);
	add("component.set", "Change fields of the component `key` with a JSON Merge Patch (RFC 7386; null clears a field: on a node of the scene the field falls back to the referenced desc's value, inside a prefab instance to the prefab's); inside a prefab instance the change becomes override records. "
		"A reference with a guid is answered `busy` while the editor's asset index is still being built",
		args_with(R"("ref":@REF@,"key":{"type":"string","minLength":1},"patch":{"type":"object"})", R"("ref","key","patch")"),
		generation_result, &component_set);
	add("timeline.player.set_clip", "Make the timeline player of a node play `clip` (a res:// .anim.desc): one step of undo. A node "
			"without a timeline_player_desc component gets one; inside a prefab instance the change is an override record and the player must be there",
		args_with(R"("ref":@REF@,"clip":{"type":"string","minLength":1})", R"("ref","clip")"), generation_result, &player_set_clip);
	add("timeline.preview", "Turn the editor's preview of the timeline player of a node on or off (Edit only, refused in Play and in a "
			"world without scn::timeline). On plays the clip from its start in the editor, or with `time` holds the pose of that moment "
			"(paused); `clip` shows another clip than the player's while the preview lasts; off, or the end of a once clip, puts back every value it wrote. Nothing of it is saved or recorded for undo, and "
			"any edit of the level ends it",
		R"({"type":"object","properties":{"ref":@REF@,"on":{"type":"boolean","description":"true starts the preview, false ends it"},)"
		R"("time":{"type":"number","minimum":0,"description":"with on: true, the clip's time in seconds to hold, paused (the player stays playing, no events); at or past the clip's duration it holds the end pose. Without it, on: true plays from 0"},)"
		R"("clip":{"type":"string","minLength":1,"description":"with on: true, the res:// tag of the .anim.desc to show instead of the player's own, which comes back when the preview ends"}},"required":["ref","on"],"additionalProperties":false})",
		R"({"type":"object","properties":{"preview":{"type":"boolean","description":"the player's preview now"}},"required":["preview"]})",
		&timeline_preview);
	add("transform.set", "Set position, rotation (Euler degrees) and/or scale of a node; inside a prefab instance as override records",
		args_with(R"("ref":@REF@,"position":{"type":"array","items":{"type":"number"}},"rotation":{"type":"array","items":{"type":"number"}},"scale":{"type":"array","items":{"type":"number"}})",
			R"("ref")"),
		generation_result, &transform_set);
	add("world.systems.add", "Add a registered system (game module systems included) to a world's list at `index` (default: last); an unknown name is refused with the registered ones, a system already in the list too",
		args_with(R"("world":{"type":"string","description":"world name; default the active world"},"system":{"type":"string","minLength":1},)" + std::string(index_arg_schema),
			R"("system")"),
		systems_result, &world_systems_add);
	add("world.systems.remove", "Remove a system from a world's list (also one that is no longer registered)",
		args_with(R"("world":{"type":"string"},"system":{"type":"string","minLength":1})", R"("system")"), systems_result, &world_systems_remove);
	add("world.systems.move", "Move a system of a world's list to place `to` (0..n-1); the order is the order within a phase",
		args_with(R"("world":{"type":"string"},"system":{"type":"string","minLength":1},"to":{"type":"integer","minimum":0})", R"("system","to")"),
		systems_result, &world_systems_move);
	{
		cmd::command_desc list;
		list.id = "world.systems.list";
		list.summary = "The systems of a world in order, each with `known` (registered or not), its phase and run_in_edit, and the registered systems that are not in the list (`available`)";
		list.args_schema = parse_schema(R"({"type":"object","properties":{"world":{"type":"string","description":"world name; default the active world"}},"additionalProperties":false})");
		list.result_schema = parse_schema(R"({"type":"object","properties":{"world":{"type":"string"},"generation":{"type":"integer"},
			"systems":{"type":"array","items":{"type":"object","properties":{"name":{"type":"string"},"known":{"type":"boolean"},"phase":{"type":"string"},"run_in_edit":{"type":"boolean"}},"required":["name","known"]}},
			"available":{"type":"array","items":{"type":"object","properties":{"name":{"type":"string"},"phase":{"type":"string"},"run_in_edit":{"type":"boolean"}},"required":["name"]}}},
			"required":["world","generation","systems","available"]})");
		list.category = cmd::agent_category::read;
		list.invoke = [ctx](const cmd::call& call) { return world_systems_list(*ctx, call); };
		registration added = commands.add(std::move(list));
		if (added.active()) out.push_back(std::move(added));
	}
	return out;
}

edt::live_player edt::find_live_player(const editor_services& services, std::string_view world, std::span<const std::uint64_t> path)
{
	live_player out;
	scn::context_set* level = services.level_set();
	if (!level || path.empty() || !level->has(world)) return out;
	scn::world_context& context = level->get(world);
	entt::registry& reg = context.state();
	const entt::entity entity = scn::node_index::get(reg).find(path);
	if (entity == entt::null || !reg.valid(entity)) return out;
	out.player = reg.try_get<scn::timeline_player>(entity);
	if (!out.player) return out;
	out.registry = &reg;
	out.entity = entity;
	const auto& systems = context.systems();
	out.runs_timeline = systems && std::ranges::find(*systems, std::string_view{ "scn::timeline" }) != systems->end();
	return out;
}

std::size_t edt::end_finished_previews(scn::context_set& level)
{
	std::size_t ended = 0;
	level.for_each([&ended](scn::world_context& context) {
		entt::registry& reg = context.state();
		std::vector<entt::entity> finished;
		reg.view<scn::timeline_player>().each([&finished, &reg](entt::entity entity, scn::timeline_player& player) {
			if (player.preview && !player.playing) {
				player.preview = false;
				edt::put_own_clip_back(reg, entity, player);
				finished.push_back(entity);
			}
		});
		for (const entt::entity entity : finished) edt::drop_temporary_player(reg, entity);
		ended += finished.size();
	});
	return ended;
}
