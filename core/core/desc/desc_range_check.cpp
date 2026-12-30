#include "desc_range_check.h"
#include <snk/desc/desc_json_ops.h>
#include <snk/desc/desc_schema.h>
#include <snk/resource/res_diagnostics.h>
#include <charconv>
#include <format>
#include <string>
#include <vector>

namespace json = boost::json;

namespace
{
	constexpr int k_max_depth = 16;
	// Of one document: an array of thousands of bad numbers is one problem, not thousands of rows.
	constexpr std::size_t k_max_warnings = 20;

	// The member a JSON pointer names, without copying the object it is looked up in.
	const json::value* member_at(const json::object& body, std::string_view pointer)
	{
		std::vector<std::string> tokens;
		if (!desc::json_pointer_tokens(pointer, tokens) || tokens.empty()) return nullptr;
		const json::value* found = body.if_contains(tokens.front());
		for (std::size_t i = 1; found && i < tokens.size(); ++i) {
			const json::object* inner = found->if_object();
			found = inner ? inner->if_contains(tokens[i]) : nullptr;
		}
		return found;
	}

	struct range_walk
	{
		const desc::schema_registry& types;
		std::string_view type_name;
		// Of the value being looked at; grows and shrinks with the walk, so a value in range costs no string.
		std::string at{};
		std::size_t reported = 0;
		std::size_t left_out = 0;

		template<class Visit>
		void below_at(std::string_view tail, const Visit& visit)
		{
			const std::size_t length = at.size();
			at += tail;
			visit();
			at.resize(length);
		}

		template<class Visit>
		void items(const json::array& array, const Visit& visit)
		{
			for (std::size_t i = 0; i < array.size(); ++i) {
				char index[24];
				index[0] = '/';
				const auto end = std::to_chars(index + 1, index + sizeof(index), i).ptr;
				below_at({ index, end }, [&] { visit(array[i]); });
			}
		}

		void number(const desc::field_schema& field, desc::field_kind kind, const json::value& value)
		{
			if (!value.is_number()) return;
			const desc::field_range& range = *field.range;
			const double found = value.to_number<double>();
			// A float field is compared as the float it is read into: 0.1 is not below a minimum of 0.1f.
			const bool narrow = kind != desc::field_kind::f64 && kind != desc::field_kind::i32 && kind != desc::field_kind::u32
				&& kind != desc::field_kind::i64 && kind != desc::field_kind::u64;
			const auto below = [narrow](double a, double b) { return narrow ? static_cast<float>(a) < static_cast<float>(b) : a < b; };
			if (!below(found, range.min) && !below(range.max, found)) return;
			if (reported == k_max_warnings) {
				++left_out;
				return;
			}
			++reported;
			::res::report_load_warning(::res::diagnostic_kind::schema, at,
				std::format("'{}': {} is outside the range {}..{}; the value is kept", type_name, found, range.min, range.max));
		}

		void value_of(const desc::field_schema& field, desc::field_kind kind, const json::value& value, int depth)
		{
			if (kind == desc::field_kind::structure) {
				const desc::type_schema* nested = types.find(field.ref_type);
				if (nested && value.is_object()) object(*nested, value.as_object(), depth + 1);
				return;
			}
			if (!field.range || field.range->max <= field.range->min) return;
			if (value.is_array()) {
				items(value.as_array(), [&](const json::value& item) { number(field, kind, item); });
				return;
			}
			number(field, kind, value);
		}

		void object(const desc::type_schema& schema, const json::object& body, int depth)
		{
			if (depth > k_max_depth) return;
			for (const desc::field_schema& field : schema.fields) {
				std::string_view key = field.key;
				const json::value* value = member_at(body, key);
				for (std::size_t i = 0; !value && i < field.read_aliases.size(); ++i) {
					key = field.read_aliases[i];
					value = member_at(body, key);
				}
				// A list or map of values that no range bounds is not walked: a mesh of numbers costs nothing.
				const bool container = field.kind == desc::field_kind::array || field.kind == desc::field_kind::map;
				if (!value || (container && field.element != desc::field_kind::structure && !field.range)) continue;
				below_at(key, [&] {
					if (field.kind == desc::field_kind::array && value->is_array()) {
						items(value->as_array(), [&](const json::value& item) { value_of(field, field.element, item, depth); });
					} else if (field.kind == desc::field_kind::map && value->is_object()) {
						for (const auto& member : value->as_object()) {
							below_at("/" + ::res::json_pointer_token(member.key()), [&] { value_of(field, field.element, member.value(), depth); });
						}
					} else {
						value_of(field, field.kind, *value, depth);
					}
				});
			}
		}
	};
}

void desc::report_values_out_of_range(const type_schema& schema, const boost::json::object& body, const schema_registry& types)
{
	range_walk walk{ types, schema.name };
	walk.object(schema, body, 0);
	if (walk.left_out > 0) {
		::res::report_load_warning(::res::diagnostic_kind::schema, {},
			std::format("'{}': and {} more value(s) outside their range", schema.name, walk.left_out));
	}
}
