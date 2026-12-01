#include <snk/desc/desc_schema_ops.h>
#include <snk/common/logger/engine_log.h>
#include <snk/desc/desc_float_text.h>
#include <snk/desc/desc_json_ops.h>
#include <snk/model_codec/res_desc_binary_codec.h>
#include <snk/resource/res_diagnostics.h>
#include <snk/model_codec/res_reference.h>
#include <algorithm>
#include <atomic>
#include <charconv>
#include <cmath>
#include <cstring>
#include <format>
#include <limits>
#include <optional>
#include <stdexcept>

namespace desc
{
	namespace
	{
		constexpr std::string_view log_category = "desc";
		constexpr double double_tolerance = 1e-12;

		bool is_number(const json::value& value)
		{
			return value.is_int64() || value.is_uint64() || value.is_double();
		}

		bool is_integer(const json::value& value)
		{
			return value.is_int64() || value.is_uint64();
		}

		bool read_double(const json::value& value, double& out)
		{
			if (value.is_double()) {
				out = value.as_double();
			} else if (value.is_int64()) {
				out = static_cast<double>(value.as_int64());
			} else if (value.is_uint64()) {
				out = static_cast<double>(value.as_uint64());
			} else {
				return false;
			}
			return true;
		}

		bool read_int64(const json::value& value, std::int64_t& out)
		{
			if (value.is_int64()) {
				out = value.as_int64();
				return true;
			}
			if (value.is_uint64()) {
				if (value.as_uint64() > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max())) {
					return false;
				}
				out = static_cast<std::int64_t>(value.as_uint64());
				return true;
			}
			if (value.is_double()) {
				const double number = value.as_double();
				if (!std::isfinite(number) || number != std::floor(number) || std::fabs(number) >= 9.2e18) {
					return false;
				}
				out = static_cast<std::int64_t>(number);
				return true;
			}
			return false;
		}

		bool read_uint64(const json::value& value, std::uint64_t& out)
		{
			if (value.is_uint64()) {
				out = value.as_uint64();
				return true;
			}
			std::int64_t number = 0;
			if (!read_int64(value, number) || number < 0) {
				return false;
			}
			out = static_cast<std::uint64_t>(number);
			return true;
		}

		bool read_integer_of_kind(field_kind kind, const json::value& value, std::int64_t& signed_out, std::uint64_t& unsigned_out)
		{
			switch (kind) {
			case field_kind::i32:
				return read_int64(value, signed_out)
					&& signed_out >= std::numeric_limits<std::int32_t>::min() && signed_out <= std::numeric_limits<std::int32_t>::max();
			case field_kind::i64:
				return read_int64(value, signed_out);
			case field_kind::u32:
			case field_kind::entity:
				return read_uint64(value, unsigned_out) && unsigned_out <= std::numeric_limits<std::uint32_t>::max();
			case field_kind::u64:
				return read_uint64(value, unsigned_out);
			default:
				return false;
			}
		}

		std::size_t component_count(field_kind kind)
		{
			switch (kind) {
			case field_kind::vec2: return 2;
			case field_kind::vec3: return 3;
			case field_kind::vec4:
			case field_kind::quat:
			case field_kind::color: return 4;
			default: return 0;
			}
		}

		bool read_components(field_kind kind, const json::value& value, float* out)
		{
			const std::size_t count = component_count(kind);
			if (!value.is_array() || value.as_array().size() != count) {
				return false;
			}
			for (std::size_t i = 0; i < count; ++i) {
				double number = 0.0;
				if (!read_double(value.as_array()[i], number)) {
					return false;
				}
				out[i] = static_cast<float>(number);
			}
			return true;
		}

		bool read_node_ref(const json::value& value, std::uint64_t& out)
		{
			if (!value.is_string()) {
				return false;
			}
			const std::string_view text{ value.as_string() };
			if (text.empty() || text.size() > 16) {
				return false;
			}
			const auto [end, ec] = std::from_chars(text.data(), text.data() + text.size(), out, 16);
			return ec == std::errc{} && end == text.data() + text.size();
		}

		bool is_handle_kind(field_kind kind)
		{
			switch (kind) {
			case field_kind::string:
			case field_kind::res_tag:
			case field_kind::desc_ref:
			case field_kind::array:
			case field_kind::custom:
			case field_kind::binary_ref: return true;
			default: return false;
			}
		}

		double tolerance_for(field_kind kind, field_kind element)
		{
			const field_kind effective = kind == field_kind::array || kind == field_kind::map ? element : kind;
			switch (effective) {
			case field_kind::f64: return double_tolerance;
			case field_kind::boolean:
			case field_kind::i32:
			case field_kind::u32:
			case field_kind::i64:
			case field_kind::u64:
			case field_kind::string:
			case field_kind::enumeration:
			case field_kind::res_tag:
			case field_kind::node_ref:
			case field_kind::entity:
			case field_kind::binary_ref: return 0.0;
			default: return float_relative_tolerance;
			}
		}

		const json::value* pointer_get(const json::value& root, const std::vector<std::string>& tokens, std::size_t first)
		{
			const json::value* node = &root;
			for (std::size_t i = first; i < tokens.size(); ++i) {
				if (node->is_object()) {
					node = node->as_object().if_contains(tokens[i]);
				} else if (node->is_array()) {
					std::size_t index = 0;
					if (!json_array_index(tokens[i], node->as_array().size(), index) || index >= node->as_array().size()) {
						return nullptr;
					}
					node = &node->as_array()[index];
				} else {
					return nullptr;
				}
				if (!node) {
					return nullptr;
				}
			}
			return node;
		}

		const json::value* pointer_get_in_object(const json::object& root, std::string_view pointer)
		{
			std::vector<std::string> tokens;
			if (!json_pointer_tokens(pointer, tokens) || tokens.empty()) {
				return nullptr;
			}
			const json::value* head = root.if_contains(tokens.front());
			return head ? pointer_get(*head, tokens, 1) : nullptr;
		}

		// ---- runtime (blob) ops ----

		std::byte* blob_address(const void* obj, const field_ops& ops)
		{
			const auto* ref = static_cast<const dyn_ref*>(obj);
			return ref->blob->bytes.data() + ref->base + ops.offset;
		}

		template<typename T>
		T load(const std::byte* address)
		{
			T value;
			std::memcpy(&value, address, sizeof(T));
			return value;
		}

		template<typename T>
		void store(std::byte* address, T value)
		{
			std::memcpy(address, &value, sizeof(T));
		}

		// entt::null of a 32-bit entity: what an entity field of a blob holds when it names none.
		constexpr std::uint32_t null_entity = 0xFFFF'FFFFu;

		// As the entity fields of C++ types read (desc_describe_ops.h): a null is no entity; a number names an entity
		// of the snapshot being restored, so it is read only through ctx.entities (one it does not know reads as none).
		bool read_entity(const json::value& in, const read_context& ctx, std::uint32_t& out)
		{
			if (in.is_null()) {
				out = null_entity;
				return true;
			}
			std::uint64_t raw = 0;
			if (!read_uint64(in, raw) || raw > std::numeric_limits<std::uint32_t>::max()) {
				return false;
			}
			if (!ctx.entities) {
				egLOG_WARN("desc", "an entity reference is read only when a snapshot is restored, keeping the current one");
				return false;
			}
			const auto restored = ctx.entities->find(static_cast<std::uint32_t>(raw));
			out = restored ? *restored : null_entity;
			return true;
		}

		// A copy inside one registry keeps the entities as they are.
		struct same_entities final : entity_remap
		{
			std::optional<std::uint32_t> find(std::uint32_t saved) const override { return saved; }
		};

		json::value floats_to_json(const std::byte* address, std::size_t count)
		{
			json::array components;
			components.reserve(count);
			for (std::size_t i = 0; i < count; ++i) {
				components.push_back(json::value(float_json_number(load<float>(address + i * sizeof(float)))));
			}
			return json::value(std::move(components));
		}

		void rt_to_json(const field_ops& ops, const void* obj, json::value& out)
		{
			const std::byte* address = blob_address(obj, ops);
			switch (ops.kind) {
			case field_kind::boolean: out = json::value(load<std::uint8_t>(address) != 0); break;
			case field_kind::i32: out = json::value(static_cast<std::int64_t>(load<std::int32_t>(address))); break;
			case field_kind::i64: out = json::value(load<std::int64_t>(address)); break;
			case field_kind::u32: out = json::value(static_cast<std::uint64_t>(load<std::uint32_t>(address))); break;
			case field_kind::entity: {
				const std::uint32_t raw = load<std::uint32_t>(address);
				out = raw == null_entity ? json::value(nullptr) : json::value(static_cast<std::uint64_t>(raw));
				break;
			}
			case field_kind::u64: out = json::value(load<std::uint64_t>(address)); break;
			case field_kind::f32: out = json::value(float_json_number(load<float>(address))); break;
			case field_kind::f64: out = json::value(load<double>(address)); break;
			case field_kind::vec2:
			case field_kind::vec3:
			case field_kind::vec4:
			case field_kind::quat:
			case field_kind::color: out = floats_to_json(address, component_count(ops.kind)); break;
			case field_kind::enumeration: {
				const std::int64_t value = load<std::int32_t>(address);
				out = ops.enumeration ? enum_to_json(*ops.enumeration, value) : json::value(value);
				break;
			}
			case field_kind::node_ref: out = json::value(std::format("{:016x}", load<std::uint64_t>(address))); break;
			case field_kind::structure: {
				const auto* ref = static_cast<const dyn_ref*>(obj);
				dyn_ref child{ ref->blob, ref->base + ops.offset };
				json::object nested;
				serialize(*ops.nested, &child, nested);
				out = json::value(std::move(nested));
				break;
			}
			default: {
				const auto* ref = static_cast<const dyn_ref*>(obj);
				const std::uint32_t slot = load<std::uint32_t>(address);
				if (slot != 0 && slot <= ref->blob->handles.size()) {
					out = ref->blob->handles[slot - 1];
				} else if (ops.kind == field_kind::array) {
					out = json::value(json::array{});
				} else if (ops.kind == field_kind::custom || ops.kind == field_kind::binary_ref) {
					out = json::value();
				} else {
					out = json::value(std::string_view{});
				}
				break;
			}
			}
		}

		bool rt_from_json(const field_ops& ops, void* obj, const json::value& in, const read_context& ctx)
		{
			// write_policy::null_if_empty declares that a null stands for the empty value of the field.
			if (in.is_null() && ops.accepts_null) {
				switch (ops.kind) {
				case field_kind::res_tag:
				case field_kind::string:
				case field_kind::desc_ref: return rt_from_json(ops, obj, json::value(std::string_view{}), ctx);
				case field_kind::array: return rt_from_json(ops, obj, json::value(json::array{}), ctx);
				case field_kind::enumeration:
					if (ops.enumeration && ops.enumeration->null_value) {
						return rt_from_json(ops, obj, enum_to_json(*ops.enumeration, *ops.enumeration->null_value), ctx);
					}
					break;
				default: break;
				}
			}
			std::byte* address = blob_address(obj, ops);
			std::int64_t signed_value = 0;
			std::uint64_t unsigned_value = 0;
			switch (ops.kind) {
			case field_kind::boolean:
				if (!in.is_bool()) {
					return false;
				}
				store<std::uint8_t>(address, static_cast<std::uint8_t>(in.as_bool() ? 1 : 0));
				return true;
			case field_kind::i32:
				if (!read_integer_of_kind(ops.kind, in, signed_value, unsigned_value)) {
					return false;
				}
				store<std::int32_t>(address, static_cast<std::int32_t>(signed_value));
				return true;
			case field_kind::i64:
				if (!read_integer_of_kind(ops.kind, in, signed_value, unsigned_value)) {
					return false;
				}
				store<std::int64_t>(address, signed_value);
				return true;
			case field_kind::u32:
				if (!read_integer_of_kind(ops.kind, in, signed_value, unsigned_value)) {
					return false;
				}
				store<std::uint32_t>(address, static_cast<std::uint32_t>(unsigned_value));
				return true;
			case field_kind::entity: {
				std::uint32_t raw = null_entity;
				if (!read_entity(in, ctx, raw)) {
					return false;
				}
				store<std::uint32_t>(address, raw);
				return true;
			}
			case field_kind::u64:
				if (!read_integer_of_kind(ops.kind, in, signed_value, unsigned_value)) {
					return false;
				}
				store<std::uint64_t>(address, unsigned_value);
				return true;
			case field_kind::f32:
			case field_kind::f64: {
				double number = 0.0;
				if (!read_double(in, number)) {
					return false;
				}
				if (ops.kind == field_kind::f32) {
					store<float>(address, static_cast<float>(number));
				} else {
					store<double>(address, number);
				}
				return true;
			}
			case field_kind::vec2:
			case field_kind::vec3:
			case field_kind::vec4:
			case field_kind::quat:
			case field_kind::color: {
				float components[4] = {};
				if (!read_components(ops.kind, in, components)) {
					return false;
				}
				std::memcpy(address, components, component_count(ops.kind) * sizeof(float));
				return true;
			}
			case field_kind::enumeration: {
				std::int64_t value = 0;
				if (ops.enumeration) {
					const auto converted = enum_from_json(*ops.enumeration, in);
					if (!converted) {
						return false;
					}
					value = *converted;
				} else if (!read_int64(in, value)) {
					return false;
				}
				if (value < std::numeric_limits<std::int32_t>::min() || value > std::numeric_limits<std::int32_t>::max()) {
					return false;
				}
				store<std::int32_t>(address, static_cast<std::int32_t>(value));
				return true;
			}
			case field_kind::node_ref:
				if (!read_node_ref(in, unsigned_value)) {
					return false;
				}
				store<std::uint64_t>(address, unsigned_value);
				return true;
			case field_kind::structure: {
				if (!in.is_object()) {
					return false;
				}
				const auto* ref = static_cast<const dyn_ref*>(obj);
				dyn_ref child{ ref->blob, ref->base + ops.offset };
				deserialize(*ops.nested, &child, in.as_object(), ctx);
				return true;
			}
			default: {
				if (!json_fits(ops.kind, ops.element, ops.enumeration.get(), in, ops.accepts_null)) {
					return false;
				}
				// In the default resource: the input may live in a resource of the caller's (a module's arena, its own Boost.JSON)
				// that is gone before the blob is (#826).
				json::value stored(in, json::storage_ptr{});
				// A {guid, path} reference (#758, #881): the field holds the tag, as a described res::tag or desc_ref
				// field does. An inline desc of a desc_ref stays an object.
				const auto as_path = [&ctx](field_kind kind, json::value& item) {
					if (!item.is_object()) {
						return;
					}
					const std::optional<res::tag> tag = reference_tag(item, ctx);
					if (tag || kind == field_kind::res_tag) {
						item = json::value(tag.value_or(res::tag{}).view());
					}
				};
				const auto is_reference = [](field_kind kind) {
					return kind == field_kind::res_tag || kind == field_kind::desc_ref;
				};
				if (is_reference(ops.kind)) {
					as_path(ops.kind, stored);
				} else if (ops.kind == field_kind::array && is_reference(ops.element) && stored.is_array()) {
					for (json::value& item : stored.as_array()) {
						as_path(ops.element, item);
					}
				}
				if (ops.kind == field_kind::array && ops.element == field_kind::entity && in.is_array()) {
					for (json::value& item : stored.as_array()) {
						std::uint32_t raw = null_entity;
						if (!read_entity(item, ctx, raw)) {
							return false;
						}
						item = raw == null_entity ? json::value(nullptr) : json::value(static_cast<std::uint64_t>(raw));
					}
				}
				auto& handles = static_cast<const dyn_ref*>(obj)->blob->handles;
				const std::uint32_t slot = load<std::uint32_t>(address);
				if (slot != 0 && slot <= handles.size()) {
					handles[slot - 1] = std::move(stored);
				} else {
					handles.push_back(std::move(stored));
					store<std::uint32_t>(address, static_cast<std::uint32_t>(handles.size()));
				}
				return true;
			}
			}
		}

		bool rt_equal(const field_ops& ops, const void* a, const void* b)
		{
			json::value left;
			json::value right;
			rt_to_json(ops, a, left);
			rt_to_json(ops, b, right);
			return json_equal(left, right);
		}

		void rt_assign(const field_ops& ops, void* dst, const void* src)
		{
			if (ops.kind == field_kind::structure) {
				const auto* from = static_cast<const dyn_ref*>(src);
				const auto* to = static_cast<const dyn_ref*>(dst);
				dyn_ref from_child{ from->blob, from->base + ops.offset };
				dyn_ref to_child{ to->blob, to->base + ops.offset };
				for (const auto& nested : ops.nested->ops) {
					nested.assign(nested, &to_child, &from_child);
				}
				return;
			}
			if (is_handle_kind(ops.kind)) {
				json::value value;
				rt_to_json(ops, src, value);
				if (!value.is_null()) {
					const same_entities same;
					read_context ctx;
					ctx.entities = &same;
					rt_from_json(ops, dst, value, ctx);
				}
				return;
			}
			std::memmove(blob_address(dst, ops), blob_address(src, ops), layout_of(ops.kind).size);
		}

		// What write_policy::null_if_empty turns into an explicit null: no value, an empty tag/string/array, or the
		// enumerator the enum declares as its null.
		bool is_empty_value(const field_ops& ops, const json::value& value)
		{
			if (!is_valid_value(value)) {
				return true;
			}
			if (ops.kind == field_kind::enumeration && ops.enumeration && ops.enumeration->null_value) {
				const auto converted = enum_from_json(*ops.enumeration, value);
				return converted && *converted == *ops.enumeration->null_value;
			}
			return false;
		}

		std::shared_ptr<const enum_schema> resolve_enum(const field_schema& field, const schema_registry& resolve)
		{
			const bool wants_enum = field.kind == field_kind::enumeration || ((field.kind == field_kind::array || field.kind == field_kind::map) && field.element == field_kind::enumeration);
			if (!wants_enum || field.ref_type.empty()) {
				return nullptr;
			}
			const enum_schema* found = resolve.find_enum(field.ref_type);
			return found ? std::make_shared<const enum_schema>(*found) : nullptr;
		}

		json::value zero_json(const field_ops& ops);

		// Every field of a structure at its default, or at the empty value of its kind when it has none: what a null for the
		// whole structure sets it back to.
		json::value defaults_object(const schema_binding& nested)
		{
			json::value out(json::object{});
			for (std::size_t i = 0; i < nested.schema->fields.size(); ++i) {
				const field_schema& field = nested.schema->fields[i];
				json::value value = field.default_value.is_null() ? zero_json(nested.ops[i]) : field.default_value;
				if (!value.is_null()) {
					json_pointer_set(out, field.key, std::move(value));
				}
			}
			return out;
		}

		// What a field is set back to by a null in the file (field_schema::optional): its kind's empty value. Null: the null itself is
		// the reset (an entity) or the field's default is (a custom value).
		json::value zero_json(const field_ops& ops)
		{
			const auto zeros = [](std::size_t count, double last = 0.0) {
				json::array out(count, json::value(0.0));
				out.back() = last;
				return json::value(std::move(out));
			};
			switch (ops.kind) {
			case field_kind::boolean: return json::value(false);
			case field_kind::i32:
			case field_kind::i64: return json::value(std::int64_t{ 0 });
			case field_kind::u32:
			case field_kind::u64: return json::value(std::uint64_t{ 0 });
			case field_kind::f32:
			case field_kind::f64: return json::value(0.0);
			case field_kind::vec2: return zeros(2);
			case field_kind::vec3: return zeros(3);
			case field_kind::vec4: return zeros(4);
			case field_kind::quat:
			case field_kind::color: return zeros(4, 1.0);
			case field_kind::string:
			case field_kind::res_tag:
			case field_kind::desc_ref: return json::value(std::string_view{});
			case field_kind::enumeration:
				return ops.enumeration && !ops.enumeration->items.empty() ? json::value(ops.enumeration->items.front().name) : json::value();
			case field_kind::structure: return ops.nested ? defaults_object(*ops.nested) : json::value(json::object{});
			case field_kind::map: return json::value(json::object{});
			case field_kind::array: return json::value(json::array{});
			case field_kind::node_ref: return json::value(std::string_view{ "0000000000000000" });
			// An entity reads a null as "no entity" itself; a custom value has its own default (the codec's T{}), and a runtime
			// schema does not take a custom field that is optional without one (parse_type_schema). A binary_ref has no empty
			// range: no value is "no range", and a runtime schema does not take one that is optional.
			case field_kind::entity:
			case field_kind::custom:
			case field_kind::binary_ref: break;
			}
			return json::value();
		}

		void apply_defaults(const schema_binding& binding, dyn_ref ref)
		{
			for (std::size_t i = 0; i < binding.ops.size(); ++i) {
				const field_ops& ops = binding.ops[i];
				const json::value& value = binding.schema->fields[i].default_value;
				// An entity is no number of its own: zeroed bytes would name entity 0, a live one.
				if (ops.kind == field_kind::entity) {
					store<std::uint32_t>(blob_address(&ref, ops), null_entity);
				} else if (!value.is_null()) {
					ops.from_json(ops, &ref, value, read_context{});
				} else if (ops.nested) {
					apply_defaults(*ops.nested, dyn_ref{ ref.blob, ref.base + ops.offset });
				}
			}
		}

		// ---- diff / validate ----

		void diff_untyped(const std::string& prefix, const json::value& base, const json::value& edited, std::vector<json_change>& out)
		{
			for (const auto& member : edited.as_object()) {
				const std::string pointer = prefix + "/" + res::json_pointer_token(member.key());
				const json::value* before = base.as_object().if_contains(member.key());
				if (!before) {
					out.push_back({ pointer, member.value() });
				} else if (before->is_object() && member.value().is_object()) {
					diff_untyped(pointer, *before, member.value(), out);
				} else if (!json_equal(*before, member.value(), float_relative_tolerance)) {
					out.push_back({ pointer, member.value() });
				}
			}
		}

		// A map is compared by key: a key that is new or changed is a record of its own, a key that is gone is a null one
		// (the value read of a null removes the key, so the override takes it out of what the parent holds).
		void diff_map(const std::string& pointer, const field_schema& field, const json::object& before, const json::object& after,
			std::vector<json_change>& out)
		{
			const double tolerance = tolerance_for(field.element, field.element);
			for (const auto& member : after) {
				if (member.key().empty()) continue; // no such key in a map: the read refuses it
				const std::string key_pointer = pointer + "/" + res::json_pointer_token(member.key());
				const json::value* was = before.if_contains(member.key());
				if (!was || !json_equal(*was, member.value(), tolerance)) {
					out.push_back({ key_pointer, member.value() });
				}
			}
			for (const auto& member : before) {
				if (!member.key().empty() && !after.contains(member.key())) {
					out.push_back({ pointer + "/" + res::json_pointer_token(member.key()), json::value() });
				}
			}
		}

		// The values of a keyed custom field by name: numbers compare as floats (an integer and the double of it are one value).
		void diff_keyed(const std::string& pointer, const json::object& before, const json::object& after, std::vector<json_change>& out)
		{
			const double tolerance = tolerance_for(field_kind::f32, field_kind::f32);
			for (const auto& member : after) {
				if (member.key().empty()) continue;
				const json::value* was = before.if_contains(member.key());
				if (!was || !json_equal(*was, member.value(), tolerance)) {
					out.push_back({ pointer + "/" + res::json_pointer_token(member.key()), member.value() });
				}
			}
			for (const auto& member : before) {
				if (!member.key().empty() && !after.contains(member.key())) {
					out.push_back({ pointer + "/" + res::json_pointer_token(member.key()), json::value() });
				}
			}
		}

		void diff_fields(const std::string& prefix, const type_schema& schema, const json::value& base, const json::value& edited,
			const schema_registry* resolve, std::vector<json_change>& out)
		{
			for (const auto& field : schema.fields) {
				const json::value* after = json_pointer_get(edited, field.key);
				const json::value* before = json_pointer_get(base, field.key);
				const std::string pointer = prefix + field.key;
				if (!after) {
					// An optional that was there and is not any more is an override too: its absence in the record would
					// read as "unchanged" and the parent's value would come back.
					if (field.optional && before && !before->is_null()) {
						out.push_back({ pointer, json::value() });
					}
					continue;
				}
				if (field.kind == field_kind::map && before && before->is_object() && after->is_object()) {
					diff_map(pointer, field, before->as_object(), after->as_object(), out);
					continue;
				}
				// By name as a map: an edit of one value is one change, so an override does not take the others from the parent.
				if (field.kind == field_kind::custom && field.keyed && after->is_object() && (!before || before->is_null() || before->is_object())) {
					static const json::object none;
					diff_keyed(pointer, before && before->is_object() ? before->as_object() : none, after->as_object(), out);
					continue;
				}
				if (field.kind == field_kind::structure && before && before->is_object() && after->is_object()) {
					const type_schema* nested = resolve ? resolve->find(field.ref_type) : nullptr;
					if (nested) {
						diff_fields(pointer, *nested, *before, *after, resolve, out);
					} else {
						diff_untyped(pointer, *before, *after, out);
					}
					continue;
				}
				if (!before || !json_equal(*before, *after, tolerance_for(field.kind, field.element))) {
					out.push_back({ pointer, *after });
				}
			}
		}

		const enum_schema* enum_of(const field_schema& field, const schema_registry* resolve)
		{
			return resolve && !field.ref_type.empty() ? resolve->find_enum(field.ref_type) : nullptr;
		}

		override_failure check_members(const type_schema& schema, const std::string& root_prefix, const std::string& local,
			const json::object& patch, const json::object* current, const schema_registry* resolve);

		// The elements of a list of structures, each by the schema of its type: the failure names the element and the field in it
		// ("/list/3/field"). An element that is no object is a bad value at its own index.
		override_failure check_array_items(const type_schema& nested, const std::string& at, const json::array& items, const schema_registry* resolve)
		{
			for (std::size_t i = 0; i < items.size(); ++i) {
				const std::string element_at = at + "/" + std::to_string(i);
				if (!items[i].is_object()) {
					return { override_status::bad_value, element_at };
				}
				if (auto failure = check_members(nested, element_at, {}, items[i].as_object(), nullptr, resolve); failure.status != override_status::valid) {
					return failure;
				}
			}
			return {};
		}

		const type_schema* items_schema(const field_schema& field, const schema_registry* resolve)
		{
			return field.kind == field_kind::array && field.element == field_kind::structure && resolve ? resolve->find(field.ref_type) : nullptr;
		}

		const type_schema* values_schema(const field_schema& field, const schema_registry* resolve)
		{
			return field.kind == field_kind::map && field.element == field_kind::structure && resolve ? resolve->find(field.ref_type) : nullptr;
		}

		// The values of a map of structures, the way the items of a list are: the failure names the key and the field in it
		// ("/parts/p/scale"). A null value removes its key and fits; a key is never empty.
		override_failure check_map_values(const type_schema& nested, const std::string& at, const json::object& values, const schema_registry* resolve)
		{
			for (const auto& entry : values) {
				if (entry.value().is_null()) continue;
				const std::string entry_at = at + "/" + res::json_pointer_token(entry.key());
				if (entry.key().empty() || !entry.value().is_object()) {
					return { override_status::bad_value, entry_at };
				}
				if (auto failure = check_members(nested, entry_at, {}, entry.value().as_object(), nullptr, resolve); failure.status != override_status::valid) {
					return failure;
				}
			}
			return {};
		}

		bool is_inline_desc(const json::value& value)
		{
			if (!value.is_object()) {
				return false;
			}
			const json::value* type = value.as_object().if_contains("__type");
			return type && type->is_string();
		}

		// `where` (when given) gets the full pointer of what failed: the pointer itself, or the item and the field inside it;
		// `base` is what the outer levels have consumed of it.
		override_status check_override(const type_schema& schema, std::string_view pointer, const json::value& value, const schema_registry* resolve,
			std::string* where = nullptr, const std::string& base = {})
		{
			if (where) *where = base + std::string(pointer);
			const auto inside = [&](const std::string& consumed, const override_failure& failure) {
				if (where) *where = base + consumed + failure.pointer;
				return failure.status;
			};
			for (const auto& field : schema.fields) {
				const bool is_alias = std::ranges::find(field.read_aliases, pointer, [](const std::string& alias) { return std::string_view{ alias }; }) != field.read_aliases.end();
				if (pointer == field.key || is_alias) {
					if (field.kind == field_kind::structure && value.is_object()) {
						if (const type_schema* nested = resolve ? resolve->find(field.ref_type) : nullptr) {
							return inside(std::string(pointer), check_members(*nested, {}, {}, value.as_object(), nullptr, resolve));
						}
					}
					if (field.optional && value.is_null()) {
						return override_status::valid;
					}
					if (value.is_array()) {
						if (const type_schema* nested = items_schema(field, resolve)) {
							return inside(std::string(pointer), check_array_items(*nested, {}, value.as_array(), resolve));
						}
					}
					if (field.kind == field_kind::map && field.element == field_kind::structure && value.is_object()) {
						if (const type_schema* nested = resolve ? resolve->find(field.ref_type) : nullptr) {
							const override_failure failure = check_map_values(*nested, {}, value.as_object(), resolve);
							if (failure.status != override_status::valid) {
								return inside(std::string(pointer), failure);
							}
						}
					}
					if (field.kind == field_kind::desc_ref && field.reference_only && is_inline_desc(value)) {
						return override_status::bad_value;
					}
					return json_fits(field.kind, field.element, enum_of(field, resolve), value, field.write == write_policy::null_if_empty) ? override_status::valid : override_status::bad_value;
				}
			}
			for (const auto& field : schema.fields) {
				if (field.key.empty() || pointer.size() <= field.key.size() || pointer.substr(0, field.key.size()) != field.key || pointer[field.key.size()] != '/') {
					continue;
				}
				const std::string_view rest = pointer.substr(field.key.size());
				switch (field.kind) {
				case field_kind::structure: {
					const type_schema* nested = resolve ? resolve->find(field.ref_type) : nullptr;
					return nested ? check_override(*nested, rest, value, resolve, where, base + field.key) : override_status::valid;
				}
				case field_kind::array: {
					std::vector<std::string> tokens;
					if (!json_pointer_tokens(rest, tokens) || tokens.empty()) {
						return override_status::stale;
					}
					std::size_t index = 0;
					if (!json_array_index(tokens.front(), std::numeric_limits<std::size_t>::max() - 1, index)) {
						return override_status::stale;
					}
					const type_schema* nested = items_schema(field, resolve);
					if (tokens.size() > 1) {
						const std::size_t inner = rest.find('/', 1);
						return nested && inner != std::string_view::npos
							? check_override(*nested, rest.substr(inner), value, resolve, where, base + field.key + std::string(rest.substr(0, inner))) : override_status::valid;
					}
					if (nested) {
						return value.is_object() ? inside(field.key + std::string(rest), check_members(*nested, {}, {}, value.as_object(), nullptr, resolve)) : override_status::bad_value;
					}
					return json_fits(field.element, field_kind::boolean, enum_of(field, resolve), value) ? override_status::valid : override_status::bad_value;
				}
				case field_kind::map: {
					std::vector<std::string> tokens;
					if (!json_pointer_tokens(rest, tokens) || tokens.empty()) {
						return override_status::stale;
					}
					// A map has no empty key: the schema refuses it, as the read does.
					if (tokens.front().empty()) {
						return override_status::bad_value;
					}
					const type_schema* nested = field.element == field_kind::structure && resolve ? resolve->find(field.ref_type) : nullptr;
					if (tokens.size() > 1) {
						const std::size_t inner = rest.find('/', 1);
						return nested && inner != std::string_view::npos
							? check_override(*nested, rest.substr(inner), value, resolve, where, base + field.key + std::string(rest.substr(0, inner))) : override_status::valid;
					}
					if (value.is_null()) {
						return override_status::valid;
					}
					if (nested) {
						return value.is_object() ? inside(field.key + std::string(rest), check_members(*nested, {}, {}, value.as_object(), nullptr, resolve)) : override_status::bad_value;
					}
					return json_fits(field.element, field_kind::boolean, enum_of(field, resolve), value) ? override_status::valid : override_status::bad_value;
				}
				case field_kind::custom:
					return override_status::valid;
				// A range is the whole object or nothing: a part of it names bytes no hash covers.
				case field_kind::binary_ref:
					return override_status::bad_value;
				case field_kind::vec2:
				case field_kind::vec3:
				case field_kind::vec4:
				case field_kind::quat:
				case field_kind::color: {
					std::vector<std::string> tokens;
					std::size_t index = 0;
					if (!json_pointer_tokens(rest, tokens) || tokens.size() != 1 || !json_array_index(tokens.front(), component_count(field.kind) - 1, index) || tokens.front() == "-") {
						return override_status::stale;
					}
					return is_number(value) ? override_status::valid : override_status::bad_value;
				}
				default:
					break;
				}
			}
			return override_status::stale;
		}

		override_failure check_members(const type_schema& schema, const std::string& root_prefix, const std::string& local,
			const json::object& patch, const json::object* current, const schema_registry* resolve)
		{
			for (const auto& member : patch) {
				if (member.value().is_null()) continue;
				const std::string here = local + "/" + res::json_pointer_token(member.key());
				const json::value* now = current ? current->if_contains(member.key()) : nullptr;
				const json::object* now_object = now && now->is_object() ? &now->as_object() : nullptr;

				if (member.value().is_array()) {
					const field_schema* field = schema.find_field(here);
					if (const type_schema* nested = field ? items_schema(*field, resolve) : nullptr) {
						if (auto failure = check_array_items(*nested, root_prefix + here, member.value().as_array(), resolve); failure.status != override_status::valid) {
							return failure;
						}
						continue;
					}
				}

				if (member.value().is_object()) {
					const field_schema* map_field = schema.find_field(here);
					if (const type_schema* nested = map_field ? values_schema(*map_field, resolve) : nullptr) {
						if (auto failure = check_map_values(*nested, root_prefix + here, member.value().as_object(), resolve); failure.status != override_status::valid) {
							return failure;
						}
						continue;
					}
					if (is_field_container(schema, here, resolve)) {
						if (auto failure = check_members(schema, root_prefix, here, member.value().as_object(), now_object, resolve); failure.status != override_status::valid) {
							return failure;
						}
						continue;
					}
					const field_schema* field = schema.find_field(here);
					const type_schema* nested = field && field->kind == field_kind::structure && resolve ? resolve->find(field->ref_type) : nullptr;
					if (nested) {
						if (auto failure = check_members(*nested, root_prefix + here, {}, member.value().as_object(), now_object, resolve); failure.status != override_status::valid) {
							return failure;
						}
						continue;
					}
				}

				const auto status = check_override(schema, here, now ? *now : member.value(), resolve);
				if (status != override_status::valid) return { status, root_prefix + here };
			}
			return {};
		}
	}

	override_failure check_override_object(const type_schema& schema, const json::object& patch, const json::object* current, const schema_registry* resolve)
	{
		return check_members(schema, {}, {}, patch, current, resolve);
	}

	namespace
	{
		std::string expectation_of(const field_schema& field)
		{
			switch (field.kind) {
			case field_kind::structure: return field.ref_type.empty() ? std::string{ "an object" } : std::format("an object of '{}'", field.ref_type);
			case field_kind::array: return "a list";
			case field_kind::map: return "an object (key to value)";
			case field_kind::binary_ref: return "a range of the binary file {offset, size, sha256, layout}, written only by saving the mesh";
			case field_kind::enumeration: return field.ref_type.empty() ? std::string{ "an enumeration value" } : std::format("one of the values of '{}'", field.ref_type);
			default: return std::format("a value of kind {}", to_string(field.kind));
			}
		}

		std::string element_expectation_of(const field_schema& field)
		{
			if (field.element == field_kind::structure) {
				return field.ref_type.empty() ? std::string{ "an object" } : std::format("an object of '{}'", field.ref_type);
			}
			if (field.element == field_kind::enumeration) {
				return field.ref_type.empty() ? std::string{ "an enumeration value" } : std::format("one of the values of '{}'", field.ref_type);
			}
			return std::format("a value of kind {}", to_string(field.element));
		}

		// Where a failure pointer lands: the schema whose field it names (`owner`: the element's type for "/parts/1/gone"),
		// the field (null when no field of the owner is meant) and whether it is the field's own value or one of its items.
		struct failure_site
		{
			const type_schema* owner = nullptr;
			const field_schema* field = nullptr;
			bool item = false;
		};

		failure_site locate_failure(const type_schema& schema, std::string_view pointer, const schema_registry* resolve)
		{
			const type_schema* current = &schema;
			std::string_view rest = pointer;
			for (int depth = 0; depth < 16 && current; ++depth) {
				const field_schema* best = nullptr;
				for (const auto& field : current->fields) {
					if (field.key.empty() || !rest.starts_with(field.key)) continue;
					if (rest.size() > field.key.size() && rest[field.key.size()] != '/') continue;
					if (!best || field.key.size() > best->key.size()) best = &field;
				}
				if (!best) return { current, nullptr, false };
				rest.remove_prefix(best->key.size());
				if (rest.empty()) return { current, best, false };
				const type_schema* nested = resolve && !best->ref_type.empty() ? resolve->find(best->ref_type) : nullptr;
				if (best->kind == field_kind::structure) {
					current = nested;
					continue;
				}
				if (best->kind == field_kind::array || best->kind == field_kind::map) {
					const std::size_t inner = rest.find('/', 1);
					if (inner == std::string_view::npos) return { current, best, true };
					rest.remove_prefix(inner);
					current = best->element == field_kind::structure ? nested : nullptr;
					continue;
				}
				return {};
			}
			return {};
		}
	}

	std::string override_expectation(const type_schema& schema, const override_failure& failure, const schema_registry* resolve)
	{
		if (failure.status != override_status::bad_value) {
			return {};
		}
		const failure_site site = locate_failure(schema, failure.pointer, resolve);
		if (!site.field) return {};
		return site.item ? element_expectation_of(*site.field) : expectation_of(*site.field);
	}

	std::string override_owner(const type_schema& schema, const override_failure& failure, const schema_registry* resolve)
	{
		const failure_site site = locate_failure(schema, failure.pointer, resolve);
		return site.owner ? site.owner->name : schema.name;
	}

	bool json_equal(const json::value& a, const json::value& b, double tolerance)
	{
		if (is_number(a) && is_number(b)) {
			if (is_integer(a) && is_integer(b)) {
				if (a.is_int64() && b.is_int64()) {
					return a.as_int64() == b.as_int64();
				}
				if (a.is_uint64() && b.is_uint64()) {
					return a.as_uint64() == b.as_uint64();
				}
				const json::value& signed_value = a.is_int64() ? a : b;
				const json::value& unsigned_value = a.is_int64() ? b : a;
				return signed_value.as_int64() >= 0 && static_cast<std::uint64_t>(signed_value.as_int64()) == unsigned_value.as_uint64();
			}
			double left = 0.0;
			double right = 0.0;
			read_double(a, left);
			read_double(b, right);
			if (left == right) {
				return true;
			}
			return std::fabs(left - right) <= tolerance * std::max(std::fabs(left), std::fabs(right));
		}
		if (a.is_array() && b.is_array()) {
			const auto& left = a.as_array();
			const auto& right = b.as_array();
			if (left.size() != right.size()) {
				return false;
			}
			for (std::size_t i = 0; i < left.size(); ++i) {
				if (!json_equal(left[i], right[i], tolerance)) {
					return false;
				}
			}
			return true;
		}
		if (a.is_object() && b.is_object()) {
			const auto& left = a.as_object();
			const auto& right = b.as_object();
			if (left.size() != right.size()) {
				return false;
			}
			for (const auto& member : left) {
				const json::value* other = right.if_contains(member.key());
				if (!other || !json_equal(member.value(), *other, tolerance)) {
					return false;
				}
			}
			return true;
		}
		return a == b;
	}

	bool json_fits(field_kind kind, field_kind element, const enum_schema* enumeration, const json::value& value, bool accepts_null)
	{
		std::int64_t signed_value = 0;
		std::uint64_t unsigned_value = 0;
		if (value.is_null() && accepts_null) {
			switch (kind) {
			case field_kind::string:
			case field_kind::res_tag:
			case field_kind::desc_ref:
			case field_kind::map:
			case field_kind::array: return true;
			case field_kind::enumeration: return enumeration && enumeration->null_value.has_value();
			default: break;
			}
		}
		switch (kind) {
		case field_kind::boolean: return value.is_bool();
		case field_kind::i32:
		case field_kind::i64:
		case field_kind::u32:
		case field_kind::u64: return read_integer_of_kind(kind, value, signed_value, unsigned_value);
		case field_kind::entity: return value.is_null() || read_integer_of_kind(kind, value, signed_value, unsigned_value);
		case field_kind::f32:
		case field_kind::f64: return is_number(value);
		case field_kind::vec2:
		case field_kind::vec3:
		case field_kind::vec4:
		case field_kind::quat:
		case field_kind::color: {
			float components[4] = {};
			return read_components(kind, value, components);
		}
		case field_kind::string: return value.is_string();
		case field_kind::res_tag: return value.is_string() || res::reference_from_json(value).has_value();
		case field_kind::enumeration:
			if (enumeration) {
				return enum_from_json(*enumeration, value).has_value();
			}
			return value.is_string() || is_integer(value);
		case field_kind::desc_ref:
			return value.is_string() || (value.is_object() && value.as_object().if_contains("__type") && value.as_object().at("__type").is_string())
				|| res::reference_from_json(value).has_value();
		case field_kind::node_ref: return read_node_ref(value, unsigned_value);
		case field_kind::structure: return value.is_object();
		case field_kind::array:
			if (!value.is_array()) {
				return false;
			}
			return std::ranges::all_of(value.as_array(), [&](const json::value& item) {
				return json_fits(element, field_kind::boolean, enumeration, item);
			});
		case field_kind::map:
			if (!value.is_object()) {
				return false;
			}
			return std::ranges::all_of(value.as_object(), [&](const auto& item) {
				return !item.key().empty() && (item.value().is_null() || json_fits(element, field_kind::boolean, enumeration, item.value()));
			});
		case field_kind::custom: return true;
		case field_kind::binary_ref: {
			// An array is the inline data of a file written before the binary file (EPIC-79), read as before. A null is "no
			// range", what an empty slot reads as (#1180).
			if (value.is_null() || value.is_array()) {
				return true;
			}
			std::string error;
			return res::binary_range_from_json(value, error).has_value();
		}
		}
		return false;
	}

	std::optional<std::int64_t> enum_from_json(const enum_schema& schema, const json::value& value)
	{
		if (value.is_string()) {
			if (const enum_item* item = schema.find(std::string_view{ value.as_string() })) {
				return item->value;
			}
			return schema.fallback;
		}
		std::int64_t number = 0;
		if (is_integer(value) && read_int64(value, number) && schema.find_value(number)) {
			return number;
		}
		return std::nullopt;
	}

	json::value enum_to_json(const enum_schema& schema, std::int64_t value)
	{
		if (const enum_item* item = schema.find_value(value)) {
			return json::value(item->name);
		}
		return json::value(value);
	}

	bool json_to_double(const json::value& value, double& out)
	{
		return read_double(value, out);
	}

	bool json_to_int64(const json::value& value, std::int64_t& out)
	{
		return read_int64(value, out);
	}

	bool json_to_uint64(const json::value& value, std::uint64_t& out)
	{
		return read_uint64(value, out);
	}

	bool is_valid_value(const json::value& value)
	{
		if (value.is_null()) {
			return false;
		}
		if (value.is_string()) {
			return !value.as_string().empty();
		}
		if (value.is_array()) {
			return !value.as_array().empty();
		}
		return true;
	}

	// Arrays of structures and of custom values bind, but their elements stay opaque JSON: an entity inside one is not
	// mapped (remap_entities, read_entity). register_schema_component refuses them; any other path that brings runtime
	// blobs from a desc into a registry must refuse them as well.
	std::shared_ptr<const schema_binding> bind_runtime(type_schema schema, const schema_registry& resolve)
	{
		auto binding = std::make_shared<schema_binding>();
		binding->schema = std::make_shared<const type_schema>(std::move(schema));
		binding->object_type = &typeid(dyn_ref);

		const type_schema& owned = *binding->schema;
		binding->ops.reserve(owned.fields.size());
		for (const auto& field : owned.fields) {
			field_ops ops;
			ops.to_json = &rt_to_json;
			ops.from_json = &rt_from_json;
			ops.equal = &rt_equal;
			ops.assign = &rt_assign;
			ops.kind = field.kind;
			ops.element = field.element;
			ops.offset = field.offset;
			ops.enumeration = resolve_enum(field, resolve);
			ops.accepts_null = field.write == write_policy::null_if_empty;

			std::uint32_t size = layout_of(field.kind).size;
			if (field.kind == field_kind::structure) {
				const type_schema* nested = resolve.find(field.ref_type);
				if (!nested) {
					throw std::runtime_error(std::format("schema '{}': structure field '{}' references unknown schema '{}'", owned.name, field.name, field.ref_type));
				}
				ops.nested = bind_runtime(*nested, resolve);
				size = nested->layout.size;
			}
			if (field.offset + size > owned.layout.size) {
				throw std::runtime_error(std::format("schema '{}': field '{}' does not fit the blob layout (compute_layout was not run?)", owned.name, field.name));
			}
			binding->ops.push_back(std::move(ops));
		}
		return binding;
	}

	dyn_blob make_blob(const schema_binding& binding)
	{
		dyn_blob blob;
		blob.bytes.assign(binding.schema->layout.size, std::byte{ 0 });
		dyn_ref ref{ &blob, 0 };
		apply_defaults(binding, ref);
		return blob;
	}

	void serialize(const schema_binding& binding, const void* obj, json::object& out)
	{
		json::value document(std::move(out));
		const auto& fields = binding.schema->fields;
		for (std::size_t i = 0; i < fields.size(); ++i) {
			const field_schema& field = fields[i];
			if (field.write == write_policy::never) {
				continue;
			}
			json::value value;
			binding.ops[i].to_json(binding.ops[i], obj, value);
			if (field.write == write_policy::null_if_empty && is_empty_value(binding.ops[i], value)) {
				value = json::value();
			} else if (value.is_null()) {
				continue;
			}
			if (field.write == write_policy::if_valid && !is_valid_value(value)) {
				continue;
			}
			if (field.write == write_policy::if_not_default && json_equal(value, field.default_value)) {
				continue;
			}
			if (!json_pointer_set(document, field.key, std::move(value))) {
				egLOG_WARN(log_category, "'{}': cannot write field '{}' at '{}'", binding.schema->name, field.name, field.key);
			}
		}
		out = std::move(document.as_object());
	}

	void deserialize(const schema_binding& binding, void* obj, const json::object& in)
	{
		deserialize(binding, obj, in, read_context{});
	}

	std::vector<std::string> known_keys(const schema_binding& binding)
	{
		std::vector<std::string> known;
		known.reserve(binding.schema->fields.size());
		std::vector<std::string> tokens;
		const auto remember = [&](const std::string& pointer) {
			if (json_pointer_tokens(pointer, tokens) && !tokens.empty()) {
				known.push_back(tokens.front());
			}
		};
		for (const field_schema& field : binding.schema->fields) {
			remember(field.key);
			for (const auto& alias : field.read_aliases) {
				remember(alias);
			}
		}
		return known;
	}

	std::vector<std::string> unknown_keys(std::span<const std::string> known, const json::object& in)
	{
		std::vector<std::string> unknown;
		for (const auto& member : in) {
			const std::string_view key{ member.key() };
			if (!key.starts_with("__") && std::ranges::find(known, key) == known.end()) {
				unknown.emplace_back(key);
			}
		}
		return unknown;
	}

	std::vector<std::string> unknown_keys(const schema_binding& binding, const json::object& in)
	{
		return unknown_keys(known_keys(binding), in);
	}

	void deserialize(const schema_binding& binding, void* obj, const json::object& in, const read_context& ctx)
	{
		const auto& fields = binding.schema->fields;
		for (std::size_t i = 0; i < fields.size(); ++i) {
			const field_schema& field = fields[i];
			const json::value* value = pointer_get_in_object(in, field.key);
			for (const auto& alias : field.read_aliases) {
				if (!value) {
					value = pointer_get_in_object(in, alias);
				}
			}
			read_context field_ctx = ctx;
			field_ctx.field_pointer = field.key;
			if (!value) {
				continue;
			}
			bool fits = binding.ops[i].from_json(binding.ops[i], obj, *value, field_ctx);
			// A null for an optional field is "not set": the field goes back to its default, or to the empty value of its kind
			// when it has none (a std::optional reads the null itself: nullopt). Not a bad value, and the check of an override
			// accepts the same null; under a __parent it takes the parent's value away.
			if (!fits && field.optional && value->is_null()) {
				const json::value reset = field.default_value.is_null() ? zero_json(binding.ops[i]) : field.default_value;
				if (!reset.is_null()) {
					binding.ops[i].from_json(binding.ops[i], obj, reset, field_ctx);
				}
				fits = true;
			}
			if (!fits) {
				egLOG_WARN(log_category, "'{}': value of '{}' does not fit {}, keeping the current one", binding.schema->name, field.key, to_string(field.kind));
				// The load goes on with the current value: a warning of the resource being loaded, if any (#595). The key is
				// already a JSON pointer ("/diffuse", "/uniforms/albedo").
				::res::report_load_warning(::res::diagnostic_kind::schema, field.key,
					std::format("'{}': the value does not fit {}, the current one is kept", binding.schema->name, to_string(field.kind)));
			}
		}

		for (const std::string& key : unknown_keys(binding, in)) {
			egLOG_DEBUG(log_category, "'{}': ignoring unknown key '{}'", binding.schema->name, key);
		}
	}

	void copy(const schema_binding& src_binding, const void* src, const schema_binding& dst_binding, void* dst)
	{
		if (src == dst && &src_binding == &dst_binding) {
			return;
		}
		if (src_binding.object_type && dst_binding.object_type && *src_binding.object_type == *dst_binding.object_type
			&& (src_binding.schema == dst_binding.schema || *src_binding.schema == *dst_binding.schema)) {
			for (const auto& ops : dst_binding.ops) {
				ops.assign(ops, dst, src);
			}
			return;
		}
		egLOG_WARN(log_category, "copying '{}' to '{}' goes through JSON: only the keys both know are copied", src_binding.schema->name, dst_binding.schema->name);
		json::object transfer;
		serialize(src_binding, src, transfer);
		deserialize(dst_binding, dst, transfer);
	}

	bool equal(const schema_binding& binding, const void* a, const void* b)
	{
		return std::ranges::all_of(binding.ops, [&](const field_ops& ops) { return ops.equal(ops, a, b); });
	}

	std::vector<json_change> diff(const type_schema& schema, const json::value& base, const json::value& edited, const schema_registry* resolve)
	{
		std::vector<json_change> changes;
		diff_fields({}, schema, base, edited, resolve, changes);
		return changes;
	}

	override_status validate_override(const type_schema& schema, const json_change& record, const schema_registry* resolve)
	{
		std::string where;
		const override_status status = check_override(schema, record.pointer, record.value, resolve, &where);
		if (status == override_status::stale) {
			egLOG_WARN(log_category, "stale override '{}' for '{}': no such field, the record is kept", where, schema.name);
		} else if (status == override_status::bad_value) {
			const std::string expected = override_expectation(schema, { status, where }, resolve);
			egLOG_WARN(log_category, "override '{}' for '{}' has a value that does not fit the field{}{}", where, schema.name,
				expected.empty() ? "" : ": expected ", expected);
		}
		return status;
	}

	bool is_field_container(const type_schema& schema, std::string_view pointer, const schema_registry* resolve)
	{
		for (const auto& field : schema.fields) {
			if (field.key.size() > pointer.size() && field.key.starts_with(pointer) && field.key[pointer.size()] == '/') {
				return true;
			}
			if (field.kind == field_kind::structure && pointer.size() > field.key.size() && pointer.starts_with(field.key) && pointer[field.key.size()] == '/') {
				const type_schema* nested = resolve ? resolve->find(field.ref_type) : nullptr;
				if (nested && is_field_container(*nested, pointer.substr(field.key.size()), resolve)) {
					return true;
				}
			}
		}
		return false;
	}

	bool remap_entities(const schema_binding& binding, void* obj, const entity_remap& entities)
	{
		const auto* checked = static_cast<const dyn_ref*>(obj);
		if (!checked || !checked->blob || std::uint64_t{ checked->base } + binding.schema->layout.size > checked->blob->bytes.size()) {
			return false;
		}
		const auto remapped = [&entities](std::uint32_t raw) {
			if (raw == null_entity) {
				return null_entity;
			}
			const auto found = entities.find(raw);
			return found ? *found : null_entity;
		};
		const auto* ref = static_cast<const dyn_ref*>(obj);
		for (const field_ops& ops : binding.ops) {
			if (ops.kind == field_kind::entity) {
				std::byte* address = blob_address(obj, ops);
				store<std::uint32_t>(address, remapped(load<std::uint32_t>(address)));
			} else if (ops.kind == field_kind::structure && ops.nested) {
				dyn_ref child{ ref->blob, ref->base + ops.offset };
				remap_entities(*ops.nested, &child, entities);
			} else if (ops.kind == field_kind::array && ops.element == field_kind::entity) {
				const std::uint32_t slot = load<std::uint32_t>(blob_address(obj, ops));
				if (slot == 0 || slot > ref->blob->handles.size() || !ref->blob->handles[slot - 1].is_array()) {
					continue;
				}
				for (json::value& item : ref->blob->handles[slot - 1].as_array()) {
					std::uint64_t raw = 0;
					const std::uint32_t mapped = !item.is_null() && read_uint64(item, raw) && raw <= std::numeric_limits<std::uint32_t>::max()
						? remapped(static_cast<std::uint32_t>(raw))
						: null_entity;
					item = mapped == null_entity ? json::value(nullptr) : json::value(static_cast<std::uint64_t>(mapped));
				}
			}
		}
		return true;
	}
}

namespace
{
	std::atomic<std::uint64_t> resolve_field_count{ 0 };

	// Whether the decoded tokens of `key` are the first ones of `tokens` from `at` on.
	bool key_matches(const std::vector<std::string>& key, const std::vector<std::string>& tokens, std::size_t at)
	{
		if (key.empty() || key.size() > tokens.size() - at) {
			return false;
		}
		return std::equal(key.begin(), key.end(), tokens.begin() + static_cast<std::ptrdiff_t>(at));
	}
}

desc::resolved_field desc::resolve_field(const schema_binding& binding, std::string_view pointer)
{
	resolve_field_count.fetch_add(1, std::memory_order_relaxed);
	resolved_field out;
	std::vector<std::string> tokens;
	if (!json_pointer_tokens(pointer, tokens) || tokens.empty()) {
		out.reason = std::format("'{}' is not a JSON pointer to a field", pointer);
		return out;
	}
	const schema_binding* current = &binding;
	std::size_t at = 0;
	std::uint32_t offset = 0;
	std::string walked;
	std::vector<std::string> key;
	while (true) {
		out.addressable = out.addressable && current->addressable;
		std::size_t best = current->ops.size();
		std::size_t best_length = 0;
		for (std::size_t i = 0; i < current->ops.size() && i < current->schema->fields.size(); ++i) {
			if (json_pointer_tokens(current->schema->fields[i].key, key) && key.size() > best_length && key_matches(key, tokens, at)) {
				best = i;
				best_length = key.size();
			}
		}
		if (best == current->ops.size()) {
			out.reason = std::format("'{}' has no field '{}'", current->schema->name, tokens[at]);
			return out;
		}
		const field_ops& ops = current->ops[best];
		const field_schema& field = current->schema->fields[best];
		walked += field.key;
		at += best_length;
		if (at == tokens.size()) {
			out.kind = ops.kind;
			out.parent_offset = offset;
			out.offset = offset == k_not_animatable || ops.offset == k_not_animatable ? k_not_animatable : offset + ops.offset;
			out.leaf = &ops;
			out.schema = &field;
			return out;
		}
		if (ops.kind == field_kind::array || ops.kind == field_kind::map) {
			out.reason = std::format("not animatable: '{}' is inside a list", pointer);
			return out;
		}
		if (!ops.nested) {
			out.reason = std::format("'{}' has no fields, '{}' names one", walked, pointer);
			return out;
		}
		offset = offset == k_not_animatable || ops.offset == k_not_animatable ? k_not_animatable : offset + ops.offset;
		current = ops.nested.get();
	}
}

std::uint64_t desc::resolve_field_calls_for_tests()
{
	return resolve_field_count.load(std::memory_order_relaxed);
}
