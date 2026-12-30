#include "desc_range_check.h"
#include <snk/desc/desc_schema.h>
#include <snk/resource/res_diagnostics.h>
#include <format>
#include <string>

namespace json = boost::json;

namespace
{
	constexpr int k_max_depth = 16;

	struct range_walk
	{
		const desc::schema_registry& types;
		std::string_view type_name;

		void number(const desc::field_schema& field, desc::field_kind kind, const json::value& value, const std::string& at) const
		{
			if (!value.is_number()) return;
			const desc::field_range& range = *field.range;
			const double found = value.to_number<double>();
			// A float field is compared as the float it is read into: 0.1 is not below a minimum of 0.1f.
			const bool narrow = kind != desc::field_kind::f64 && kind != desc::field_kind::i32 && kind != desc::field_kind::u32
				&& kind != desc::field_kind::i64 && kind != desc::field_kind::u64;
			const auto below = [narrow](double a, double b) { return narrow ? static_cast<float>(a) < static_cast<float>(b) : a < b; };
			if (!below(found, range.min) && !below(range.max, found)) return;
			::res::report_load_warning(::res::diagnostic_kind::schema, at,
				std::format("'{}': {} is outside the range {}..{}; the value is kept", type_name, found, range.min, range.max));
		}

		void value_of(const desc::field_schema& field, desc::field_kind kind, const json::value& value, const std::string& at, int depth) const
		{
			if (kind == desc::field_kind::structure) {
				const desc::type_schema* nested = types.find(field.ref_type);
				if (nested && value.is_object()) object(*nested, value.as_object(), at, depth + 1);
				return;
			}
			if (!field.range || field.range->max <= field.range->min) return;
			if (value.is_array()) {
				for (std::size_t i = 0; i < value.as_array().size(); ++i) {
					number(field, kind, value.as_array()[i], std::format("{}/{}", at, i));
				}
				return;
			}
			number(field, kind, value, at);
		}

		void object(const desc::type_schema& schema, const json::object& body, const std::string& prefix, int depth) const
		{
			if (depth > k_max_depth) return;
			const json::value root(body);
			for (const desc::field_schema& field : schema.fields) {
				boost::system::error_code error;
				const json::value* value = root.find_pointer(field.key, error);
				std::string_view key = field.key;
				for (std::size_t i = 0; !value && i < field.read_aliases.size(); ++i) {
					key = field.read_aliases[i];
					value = root.find_pointer(key, error);
				}
				if (!value) continue;
				const std::string at = prefix + std::string(key);
				if (field.kind == desc::field_kind::array && value->is_array()) {
					for (std::size_t i = 0; i < value->as_array().size(); ++i) {
						value_of(field, field.element, value->as_array()[i], std::format("{}/{}", at, i), depth);
					}
				} else if (field.kind == desc::field_kind::map && value->is_object()) {
					for (const auto& member : value->as_object()) {
						value_of(field, field.element, member.value(), at + "/" + ::res::json_pointer_token(member.key()), depth);
					}
				} else {
					value_of(field, field.kind, *value, at, depth);
				}
			}
		}
	};
}

void desc::report_values_out_of_range(const type_schema& schema, const boost::json::object& body, const schema_registry& types)
{
	range_walk{ types, schema.name }.object(schema, body, {}, 0);
}
