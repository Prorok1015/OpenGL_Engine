#include "edt_schema_inspector.h"
#include "edt_asset_picker.h"
#include "edt_override_edit.h"
#include "edt_reference.h"
#include "edt_ui_metrics.h"
#include <snk/gui/gui_theme.h>
#include <snk/common/logger/engine_log.h>
#include <snk/desc/desc_float_text.h>
#include <snk/desc/desc_json_ops.h>
#include <snk/desc/desc_schema_ops.h>
#include <snk/model_codec/res_desc_binary_codec.h>
#include <snk/model_codec/res_tag.h>
#include <snk/resource/res_diagnostics.h>
#include <snk/scene/scn_strings.h>
#include <imgui.h>
#include "misc/cpp/imgui_stdlib.h"
#include <algorithm>
#include <cctype>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <charconv>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <limits>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace json = boost::json;

namespace
{
	using desc::field_kind;
	using edt::schema_ui::context;
	using edt::schema_ui::named_value_hint;
	using edt::schema_ui::widget;
	using edt::schema_ui::widget_spec;

	constexpr int max_depth = 8;
	constexpr std::size_t max_listed = 50;

	const gui::theme_semantic_colors& colors_of(const context& ctx)
	{
		static const gui::theme_semantic_colors defaults;
		return ctx.colors ? *ctx.colors : defaults;
	}

	json::value zeros(std::size_t count)
	{
		json::array components;
		for (std::size_t i = 0; i < count; ++i) {
			components.push_back(0.0);
		}
		return json::value(std::move(components));
	}

	json::value defaults_impl(const desc::type_schema& schema, const desc::schema_registry& registry, int depth, bool fill_missing);

	// A null under a map key is an override that removes the key a parent has (the read of a null takes it out): what is
	// shown has no such key.
	void drop_null_keys(const desc::type_schema& schema, const desc::schema_registry& registry, json::value& object, int depth)
	{
		if (!object.is_object() || depth >= max_depth) {
			return;
		}
		for (const auto& field : schema.fields) {
			json::value* slot = const_cast<json::value*>(desc::json_pointer_get(object, field.key));
			if (!slot) {
				continue;
			}
			// A null for an optional field is "not set": shown as absent, with its "Set", where the null is a value of the field;
			// elsewhere the read puts the default (or the zero of the kind) in its place, and that is what is shown (#861).
			if (field.optional && slot->is_null()) {
				json::value read = edt::schema_ui::null_reads_as(field, registry);
				if (read.is_null()) {
					desc::json_pointer_remove(object, field.key);
				} else {
					*slot = std::move(read);
				}
				continue;
			}
			if (field.kind == field_kind::map && slot->is_object()) {
				json::object& entries = slot->as_object();
				for (auto it = entries.begin(); it != entries.end();) {
					it = it->value().is_null() ? entries.erase(it) : std::next(it);
				}
			} else if (field.kind == field_kind::structure) {
				if (const desc::type_schema* nested = field.ref_type.empty() ? nullptr : registry.find(field.ref_type)) {
					drop_null_keys(*nested, registry, *slot, depth + 1);
				}
			}
		}
	}

	json::value zero_of(field_kind kind, std::string_view ref_type, const desc::schema_registry& registry, int depth, bool fill_missing = true)
	{
		switch (kind) {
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
		case field_kind::color: {
			json::value value = zeros(4);
			value.as_array()[3] = 1.0;
			return value;
		}
		case field_kind::string:
		case field_kind::res_tag:
		case field_kind::desc_ref:
		case field_kind::node_ref: return json::value(json::string());
		case field_kind::enumeration: {
			const desc::enum_schema* enumeration = ref_type.empty() ? nullptr : registry.find_enum(ref_type);
			if (enumeration && !enumeration->items.empty()) {
				return json::value(json::string(enumeration->items.front().name));
			}
			return json::value(json::string());
		}
		case field_kind::structure: {
			const desc::type_schema* nested = ref_type.empty() ? nullptr : registry.find(ref_type);
			if (nested && depth < max_depth) {
				return defaults_impl(*nested, registry, depth + 1, fill_missing);
			}
			return json::value(json::object());
		}
		case field_kind::array: return json::value(json::array());
		case field_kind::map: return json::value(json::object());
		case field_kind::entity:
		case field_kind::custom:
		case field_kind::binary_ref: break;
		}
		return json::value();
	}

	json::value defaults_impl(const desc::type_schema& schema, const desc::schema_registry& registry, int depth, bool fill_missing)
	{
		json::value out(json::object{});
		for (const auto& field : schema.fields) {
			// What a missing value reads as is shown (#861); only a std::optional member with no initializer reads it as
			// nullopt, "not set".
			if (field.optional && field.nullable && field.default_value.is_null()) {
				continue;
			}
			json::value value = field.default_value;
			if (value.is_null() && (fill_missing || field.kind == field_kind::structure)) {
				value = zero_of(field.kind, field.ref_type, registry, depth, fill_missing);
			}
			// Without fill_missing a field that has no default stays absent: nothing is inherited for it.
			if (value.is_null() || (!fill_missing && value.is_object() && value.as_object().empty())) {
				continue;
			}
			desc::json_pointer_set(out, field.key, std::move(value));
		}
		return out;
	}

	// A legacy key ("/texture") fills the field's own key when that one is missing.
	void resolve_aliases(const desc::type_schema& schema, json::value& object)
	{
		for (const auto& field : schema.fields) {
			if (field.read_aliases.empty() || desc::json_pointer_get(object, field.key)) {
				continue;
			}
			for (const auto& alias : field.read_aliases) {
				if (const json::value* found = desc::json_pointer_get(object, alias)) {
					json::value copy = *found;
					desc::json_pointer_set(object, field.key, std::move(copy));
					break;
				}
			}
		}
	}

	std::string join_pointer(const std::vector<std::string>& tokens, std::size_t count)
	{
		std::string out;
		for (std::size_t i = 0; i < count; ++i) {
			out += '/';
			for (const char c : tokens[i]) {
				if (c == '~') {
					out += "~0";
				} else if (c == '/') {
					out += "~1";
				} else {
					out += c;
				}
			}
		}
		return out;
	}

	// Removing "/a/b" leaves an empty "a" behind; the override would then name an object that has nothing in it.
	void prune_empty_parents(json::value& root, const std::string& pointer)
	{
		std::vector<std::string> tokens;
		if (!desc::json_pointer_tokens(pointer, tokens)) {
			return;
		}
		for (std::size_t depth = tokens.size(); depth > 1; --depth) {
			const std::string parent = join_pointer(tokens, depth - 1);
			const json::value* node = desc::json_pointer_get(root, parent);
			if (!node || !node->is_object() || !node->as_object().empty()) {
				return;
			}
			desc::json_pointer_remove(root, parent);
		}
	}

	bool same_value(const json::value& a, const json::value& b)
	{
		if (a.is_number() && b.is_number()) {
			const double x = a.to_number<double>();
			const double y = b.to_number<double>();
			return x == y || std::fabs(x - y) <= desc::float_relative_tolerance * std::max(std::fabs(x), std::fabs(y));
		}
		if (a.is_array() && b.is_array()) {
			const json::array& left = a.as_array();
			const json::array& right = b.as_array();
			if (left.size() != right.size()) {
				return false;
			}
			for (std::size_t i = 0; i < left.size(); ++i) {
				if (!same_value(left[i], right[i])) {
					return false;
				}
			}
			return true;
		}
		if (a.is_object() && b.is_object()) {
			const json::object& left = a.as_object();
			const json::object& right = b.as_object();
			if (left.size() != right.size()) {
				return false;
			}
			for (const auto& member : left) {
				const json::value* other = right.if_contains(member.key());
				if (!other || !same_value(member.value(), *other)) {
					return false;
				}
			}
			return true;
		}
		return a == b;
	}

	bool all_numbers(const json::array& array)
	{
		return std::ranges::all_of(array, [](const json::value& item) { return item.is_number(); });
	}

	std::size_t vector_size(field_kind kind)
	{
		switch (kind) {
		case field_kind::vec2: return 2;
		case field_kind::vec3: return 3;
		default: return 4;
		}
	}

	// Whether the JSON value has the shape the widget reads; anything else goes to the JSON editor untouched.
	bool suits(const desc::field_schema& field, widget kind, const json::value& value)
	{
		switch (kind) {
		case widget::checkbox: return value.is_bool();
		case widget::integer:
		case widget::real: return value.is_number();
		case widget::vector: return value.is_array() && value.as_array().size() == vector_size(field.kind) && all_numbers(value.as_array());
		case widget::color: return value.is_array() && (value.as_array().size() == 3 || value.as_array().size() == 4) && all_numbers(value.as_array());
		case widget::combo: return value.is_string() || value.is_number();
		case widget::text: return value.is_string();
		// A tag, or a {guid, path} reference (EPIC-57 section 4.4): the field shows and edits its path.
		case widget::asset: return value.is_string() || (edt::is_reference_object(value) && edt::reference_object_problem(value.as_object()).empty());
		case widget::group: return value.is_object();
		case widget::list: return value.is_array();
		case widget::map: return value.is_object();
		case widget::named:
		case widget::arguments: return value.is_object();
		case widget::hidden:
		case widget::label:
		case widget::json: return true;
		}
		return true;
	}

	const desc::enum_schema* enum_of(const desc::field_schema& field, const desc::schema_registry& registry)
	{
		return field.kind == field_kind::enumeration && !field.ref_type.empty() ? registry.find_enum(field.ref_type) : nullptr;
	}

	const desc::type_schema* nested_of(const desc::field_schema& field, const desc::schema_registry& registry)
	{
		return field.kind == field_kind::structure && !field.ref_type.empty() ? registry.find(field.ref_type) : nullptr;
	}

	void show_tooltip(const desc::field_schema& field, const widget_spec& spec)
	{
		std::string text = field.tooltip;
		if (spec.kind == widget::asset && !field.filter.empty()) {
			text += text.empty() ? "Accepts: " : "\nAccepts: ";
			text += field.filter;
		}
		if (!text.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
			ImGui::SetTooltip("%s", text.c_str());
		}
	}

	// The field a JSON pointer from the root names, through the structures it passes (a nested field's key is relative to its
	// structure): what its initializer says decides whether a removal still has to be written.
	const desc::field_schema* field_at(const desc::type_schema& schema, const desc::schema_registry& registry, std::string_view pointer,
		std::string_view prefix = {}, int depth = 0)
	{
		if (depth > max_depth) {
			return nullptr;
		}
		for (const auto& field : schema.fields) {
			const std::string full = std::string(prefix) + field.key;
			if (full == pointer) {
				return &field;
			}
			if (pointer.size() > full.size() && pointer.starts_with(full) && pointer[full.size()] == '/') {
				if (const desc::type_schema* nested = nested_of(field, registry)) {
					if (const desc::field_schema* found = field_at(*nested, registry, pointer, full, depth + 1)) {
						return found;
					}
				}
			}
		}
		return nullptr;
	}

	bool draw_field(const desc::field_schema& field, json::value& value, const std::string& pointer, const context& ctx, int depth,
		std::string_view owner = {});

	// Tells the test hook where the item just drawn is on the screen.
	void report_target(const context& ctx, const std::string& target)
	{
		if (ctx.on_target) {
			const ImVec2 min = ImGui::GetItemRectMin();
			const ImVec2 max = ImGui::GetItemRectMax();
			ctx.on_target(target, (min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f);
		}
	}

	// The mark in front of a field (S56-7): a star when the own data sets it, a quiet dot otherwise, the source in its tooltip.
	// A click opens its menu: Reset takes the record out (the field is inherited or default again), Unset (a field that
	// can be absent, now present) takes the value out; the person's choice is queued in the origin and applied with the edit.
	void draw_origin_mark(const context& ctx, const desc::field_schema& field, const std::string& pointer, const json::value* shown)
	{
		const edt::schema_ui::field_origin* origin = ctx.origin;
		if (!origin) {
			return;
		}
		const bool here = edt::schema_ui::set_here(*origin, pointer);
		// A read-only field is the code's: there is nothing to take out of the file or to take away.
		const bool can_reset = here && !field.read_only;
		const bool offers_unset = field.optional && shown && !field.read_only;
		// Where a null reads as the default, Unset of a value that is the default already would only write that null.
		const bool can_unset = offers_unset && edt::schema_ui::unset_changes_value(field, *shown, ctx.registry);
		if (here) {
			ImGui::PushStyleColor(ImGuiCol_Text, colors_of(ctx).info);
		}
		bool clicked = false;
		if (can_reset || offers_unset) {
			clicked = ImGui::SmallButton(here ? "*##mark" : ".##mark");
		} else {
			ImGui::TextDisabled("%s", here ? "*" : ".");
		}
		if (here) {
			ImGui::PopStyleColor();
		}
		report_target(ctx, pointer + "#mark");
		if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
			ImGui::SetTooltip("%s", edt::schema_ui::source_text(*origin, pointer).c_str());
		}
		if (clicked) {
			ImGui::OpenPopup("mark_menu");
		}
		if (ImGui::BeginPopup("mark_menu")) {
			if (can_reset) {
				if (ImGui::MenuItem("Reset to inherited")) {
					origin->requests.resets.push_back(pointer);
				}
				report_target(ctx, pointer + "#reset");
				if (ImGui::IsItemHovered()) {
					ImGui::SetTooltip("Take the value set here out: the parent's value, or the schema's default, comes back.");
				}
			}
			if (offers_unset) {
				if (ImGui::MenuItem("Unset", nullptr, false, can_unset)) {
					origin->requests.unsets.push_back(pointer);
				}
				report_target(ctx, pointer + "#unset");
				if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
					ImGui::SetTooltip("%s", can_unset ? "Make the field empty here, even when the parent sets a value."
						: "Here an empty value reads as the schema's default, which the field has already: Unset changes nothing.");
				}
			}
			ImGui::EndPopup();
		}
		ImGui::SameLine(0.0f, edt::em(4.0f));
	}

	bool draw_object(const desc::type_schema& schema, json::value& object, const std::string& prefix, const context& ctx, int depth)
	{
		if (!object.is_object()) {
			return false;
		}
		bool changed = false;
		for (const auto& field : schema.fields) {
			if (field.editor_hidden || field.write == desc::write_policy::never) {
				continue;
			}
			const std::string pointer = prefix + field.key;
			ImGui::PushID(field.key.c_str());
			json::value* slot = const_cast<json::value*>(desc::json_pointer_get(object, field.key));
			const bool on_the_way = ctx.revealed != nullptr && ctx.reveal.starts_with(pointer)
				&& (ctx.reveal.size() == pointer.size() || ctx.reveal[pointer.size()] == '/');
			if (on_the_way) {
				// Once: afterwards the person opens and closes the sections as ever.
				if (ctx.scroll && *ctx.scroll) ImGui::SetNextItemOpen(true);
				ImGui::BeginGroup();
			}
			if (slot) {
				changed |= draw_field(field, *slot, pointer, ctx, depth, schema.name);
			} else {
				// Only optional fields (and custom ones without a default) can be missing: they are shown as not set.
				const std::string label = edt::schema_ui::display_label(field);
				draw_origin_mark(ctx, field, pointer, nullptr);
				ImGui::TextDisabled("%s: (not set)", label.c_str());
				if (ctx.on_field) {
					ctx.on_field(pointer, widget::label);
				}
				json::value initial = field.default_value;
				if (initial.is_null()) {
					initial = edt::schema_ui::zero_value(field, ctx.registry);
				}
				if (!initial.is_null() && !field.read_only) {
					ImGui::SameLine();
					if (ImGui::SmallButton("Set")) {
						desc::json_pointer_set(object, field.key, std::move(initial));
						changed = true;
					}
				}
			}
			if (on_the_way) {
				ImGui::EndGroup();
				// A field nested in this one has taken it already.
				if (!*ctx.revealed) {
					*ctx.revealed = true;
					const gui::theme_semantic_colors defaults;
					const auto& colors = ctx.colors ? *ctx.colors : defaults;
					ImGui::GetWindowDrawList()->AddRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(),
						ImGui::ColorConvertFloat4ToU32(colors.warning));
					if (ctx.scroll && *ctx.scroll) {
						ImGui::SetScrollHereY();
						*ctx.scroll = false;
					}
				}
			}
			ImGui::PopID();
		}
		return changed;
	}

	bool edit_bool(const char* label, json::value& value)
	{
		bool flag = value.as_bool();
		if (ImGui::Checkbox(label, &flag)) {
			value = flag;
			return true;
		}
		return false;
	}

	bool edit_integer(const char* label, const desc::field_schema& field, const widget_spec& spec, json::value& value)
	{
		const float speed = spec.speed > 0.0 ? static_cast<float>(spec.speed) : 1.0f;
		const bool is_signed = field.kind == field_kind::i32 || field.kind == field_kind::i64;
		if (is_signed) {
			std::int64_t current = 0;
			if (!desc::json_to_int64(value, current)) {
				return false;
			}
			std::int64_t low = field.kind == field_kind::i32 ? std::numeric_limits<std::int32_t>::min() : std::numeric_limits<std::int64_t>::min();
			std::int64_t high = field.kind == field_kind::i32 ? std::numeric_limits<std::int32_t>::max() : std::numeric_limits<std::int64_t>::max();
			if (spec.bounded) {
				low = std::max(low, static_cast<std::int64_t>(spec.min));
				high = std::min(high, static_cast<std::int64_t>(spec.max));
			}
			if (ImGui::DragScalar(label, ImGuiDataType_S64, &current, speed, &low, &high)) {
				value = current;
				return true;
			}
			return false;
		}
		std::uint64_t current = 0;
		if (!desc::json_to_uint64(value, current)) {
			return false;
		}
		std::uint64_t low = 0;
		std::uint64_t high = field.kind == field_kind::u32 ? std::numeric_limits<std::uint32_t>::max() : std::numeric_limits<std::uint64_t>::max();
		if (spec.bounded) {
			low = std::max(low, static_cast<std::uint64_t>(std::max(spec.min, 0.0)));
			high = std::min(high, static_cast<std::uint64_t>(std::max(spec.max, 0.0)));
		}
		if (ImGui::DragScalar(label, ImGuiDataType_U64, &current, speed, &low, &high)) {
			value = current;
			return true;
		}
		return false;
	}

	float drag_speed(const widget_spec& spec)
	{
		return spec.speed > 0.0 ? static_cast<float>(spec.speed) : 0.01f;
	}

	const char* number_format(const widget_spec& spec)
	{
		return spec.format.empty() ? "%.3f" : spec.format.c_str();
	}

	bool edit_real(const char* label, const desc::field_schema& field, const widget_spec& spec, json::value& value)
	{
		double current = 0.0;
		if (!desc::json_to_double(value, current)) {
			return false;
		}
		if (field.kind == field_kind::f64) {
			double low = spec.bounded ? spec.min : 0.0;
			double high = spec.bounded ? spec.max : 0.0;
			if (ImGui::DragScalar(label, ImGuiDataType_Double, &current, drag_speed(spec), &low, &high, number_format(spec))) {
				value = current;
				return true;
			}
			return false;
		}
		float single = static_cast<float>(current);
		const float low = spec.bounded ? static_cast<float>(spec.min) : 0.0f;
		const float high = spec.bounded ? static_cast<float>(spec.max) : 0.0f;
		if (ImGui::DragFloat(label, &single, drag_speed(spec), low, high, number_format(spec))) {
			value = static_cast<double>(single);
			return true;
		}
		return false;
	}

	bool edit_vector(const char* label, const widget_spec& spec, json::value& value)
	{
		json::array& array = value.as_array();
		float components[4] = {};
		const std::size_t count = std::min<std::size_t>(array.size(), 4);
		for (std::size_t i = 0; i < count; ++i) {
			double number = 0.0;
			desc::json_to_double(array[i], number);
			components[i] = static_cast<float>(number);
		}
		const float low = spec.bounded ? static_cast<float>(spec.min) : 0.0f;
		const float high = spec.bounded ? static_cast<float>(spec.max) : 0.0f;
		bool changed = false;
		if (count == 2) {
			changed = ImGui::DragFloat2(label, components, drag_speed(spec), low, high, number_format(spec));
		} else if (count == 3) {
			changed = ImGui::DragFloat3(label, components, drag_speed(spec), low, high, number_format(spec));
		} else {
			changed = ImGui::DragFloat4(label, components, drag_speed(spec), low, high, number_format(spec));
		}
		if (changed) {
			for (std::size_t i = 0; i < count; ++i) {
				array[i] = static_cast<double>(components[i]);
			}
		}
		return changed;
	}

	bool edit_color(const char* label, json::value& value)
	{
		json::array& array = value.as_array();
		float components[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
		const std::size_t count = std::min<std::size_t>(array.size(), 4);
		for (std::size_t i = 0; i < count; ++i) {
			double number = 0.0;
			desc::json_to_double(array[i], number);
			components[i] = static_cast<float>(number);
		}
		const bool changed = count == 3 ? ImGui::ColorEdit3(label, components) : ImGui::ColorEdit4(label, components);
		if (changed) {
			for (std::size_t i = 0; i < count; ++i) {
				array[i] = static_cast<double>(components[i]);
			}
		}
		return changed;
	}

	// `null_form`: the field writes its null-mapped enumerator (enum_schema::null_value) as an explicit JSON null, so
	// a null reads as that enumerator and picking it writes a null again.
	bool edit_combo(const char* label, const desc::enum_schema& enumeration, json::value& value, bool null_form,
		const std::string& pointer, const context& ctx)
	{
		const desc::enum_item* current = nullptr;
		std::string unknown;
		if (value.is_null()) {
			if (enumeration.null_value) {
				current = enumeration.find_value(*enumeration.null_value);
			}
		} else if (value.is_string()) {
			current = enumeration.find(value.as_string());
			if (!current) {
				unknown = std::string(value.as_string());
			}
		} else {
			std::int64_t number = 0;
			if (desc::json_to_int64(value, number)) {
				current = enumeration.find_value(number);
			}
		}
		const char* preview = current ? current->name.c_str() : (unknown.empty() ? "?" : unknown.c_str());
		bool changed = false;
		if (ImGui::BeginCombo(label, preview)) {
			for (const auto& item : enumeration.items) {
				const bool selected = &item == current;
				if (ImGui::Selectable(item.name.c_str(), selected)) {
					const bool is_null_item = null_form && enumeration.null_value && item.value == *enumeration.null_value;
					value = is_null_item ? json::value() : desc::enum_to_json(enumeration, item.value);
					changed = true;
				}
				report_target(ctx, pointer + "#value/" + item.name);
				if (selected) {
					ImGui::SetItemDefaultFocus();
				}
			}
			ImGui::EndCombo();
		} else {
			report_target(ctx, pointer + "#value");
		}
		return changed;
	}

	void draw_red(const std::string& text, const context& ctx)
	{
		ImGui::PushStyleColor(ImGuiCol_Text, colors_of(ctx).error);
		ImGui::TextWrapped("%s", text.c_str());
		ImGui::PopStyleColor();
	}

	bool edit_text(const char* label, const desc::field_schema& field, const std::string& pointer, bool asset, json::value& value, const context& ctx,
		bool multiline = false)
	{
		const edt::picker::catalog* catalog = asset ? ctx.assets : nullptr;
		edt::schema_ui::map_edit_state scratch;
		edt::schema_ui::map_edit_state& state = ctx.map_state ? *ctx.map_state : scratch;
		const ImGuiID field_id = ImGui::GetID(label);
		bool changed = false;
		// The button comes first: a field whose text is wide would push it out of a narrow window.
		if (catalog) {
			ImGui::BeginDisabled(!catalog->ready());
			if (ImGui::SmallButton("...")) {
				ImGui::OpenPopup(edt::schema_ui::k_picker_popup);
			}
			report_target(ctx, pointer + "#pick");
			ImGui::EndDisabled();
			if (!catalog->ready() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
				ImGui::SetTooltip("the asset list is not ready");
			}
			const auto report_row = [&](std::string_view path) { report_target(ctx, pointer + "#pick/" + std::string(path)); };
			if (edt::schema_ui::draw_picker_popup(edt::picker::filter_of(field), *catalog, state, field_id, value, report_row)) {
				state.drop_refusals.erase(field_id);
				state.drop_notes.erase(field_id);
				changed = true;
			}
			if (!ImGui::IsPopupOpen(edt::schema_ui::k_picker_popup)) {
				state.picker_pages.erase(field_id);
				state.picker_queries.erase(field_id);
			}
			ImGui::SameLine();
		}
		// A {guid, path} reference shows its path; an edit writes the tag as a string, and saving the file writes the ID
		// of the file it names (EPIC-57 section 4.4).
		const json::object* reference = asset ? value.if_object() : nullptr;
		const std::string current = reference ? edt::reference_path_text(*reference) : std::string(value.as_string());
		const json::value* guid = reference ? reference->if_contains("guid") : nullptr;
		const std::string id = guid && guid->is_string() ? std::string(guid->as_string()) : std::string{};
		// The label goes in front of a multi-line box (ImGui puts it to the right, past the box's width, which a narrow window clips). The
		// multi-line box grows with what is pasted (a std::string with ImGui's resize callback): a fixed buffer would cut a long paste.
		bool typed = false;
		std::string typed_text;
		if (multiline && !asset) {
			ImGui::TextUnformatted(label);
			ctx.label_clicked = edt::schema_ui::label_right_clicked(label);
			const std::string box_id = std::string("##") + label;
			typed_text = current;
			typed = ImGui::InputTextMultiline(box_id.c_str(), &typed_text, ImVec2(-FLT_MIN, edt::em(78.0f)));
		} else {
			std::vector<char> buffer(std::max<std::size_t>(current.size() + 256, 512), '\0');
			std::copy(current.begin(), current.end(), buffer.begin());
			typed = ImGui::InputText(label, buffer.data(), buffer.size());
			ctx.label_clicked = edt::schema_ui::label_right_clicked(label);
			if (typed) typed_text = buffer.data();
		}
		report_target(ctx, pointer + "#value");
		if (typed) {
			value = json::string(typed_text);
			state.drop_refusals.erase(field_id);
			state.drop_notes.erase(field_id);
			changed = true;
		}
		if (!id.empty() && ImGui::IsItemHovered()) {
			ImGui::SetTooltip("ID %s", id.c_str());
		}
		if (asset && ctx.offers_open && ctx.open_reference && ctx.offers_open(pointer)) {
			ImGui::SameLine();
			if (ImGui::SmallButton("Edit...##open_reference")) {
				ctx.open_reference(pointer);
			}
			if (ImGui::IsItemHovered()) {
				ImGui::SetTooltip("Edit this material in a window of its own: what this instance gives the node, the file is not changed");
			}
		}
		if (asset && ImGui::BeginDragDropTarget()) {
			if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ASSET_PATH")) {
				// The browser sends the path below res:// with its terminating zero (the viewport turns it into a tag the same way).
				if (payload->DataSize > 0) {
					const std::string path(static_cast<const char*>(payload->Data), static_cast<std::size_t>(payload->DataSize) - 1);
					const edt::schema_ui::drop_outcome outcome = edt::schema_ui::resolve_drop(field, path, catalog);
					if (!outcome.value) {
						state.drop_refusals[field_id] = outcome.refusal;
					} else {
						value = *outcome.value;
						state.drop_refusals.erase(field_id);
						if (outcome.note.empty()) {
							state.drop_notes.erase(field_id);
						} else {
							state.drop_notes[field_id] = outcome.note;
						}
						changed = true;
					}
				}
			}
			ImGui::EndDragDropTarget();
		}
		// Below the field, so the drop target above stays the text field.
		if (asset) {
			// The text of the field: its string, or the path of a {guid, path} reference.
			const std::string shown = value.is_string() ? std::string(value.as_string()) : current;
			if (const std::string problem = edt::schema_ui::tag_text_problem(shown); !problem.empty()) {
				draw_red(problem, ctx);
			}
			if (const auto refused = state.drop_refusals.find(field_id); refused != state.drop_refusals.end()) {
				draw_red(refused->second, ctx);
			}
			if (const auto noted = state.drop_notes.find(field_id); noted != state.drop_notes.end()) {
				ImGui::TextDisabled("%s", noted->second.c_str());
			}
			if (catalog) {
				const edt::picker::reference_state verdict = edt::picker::judge_text(edt::picker::filter_of(field), shown, *catalog);
				if (verdict.severity == edt::picker::reference_state::level::error) {
					draw_red(verdict.text, ctx);
					report_target(ctx, pointer + "#problem/" + verdict.text);
				} else if (verdict.severity == edt::picker::reference_state::level::warning) {
					ImGui::PushStyleColor(ImGuiCol_Text, colors_of(ctx).warning);
					ImGui::TextWrapped("%s", verdict.text.c_str());
					ImGui::PopStyleColor();
				} else if (verdict.severity == edt::picker::reference_state::level::note) {
					ImGui::TextDisabled("%s", verdict.text.c_str());
				}
			}
		}
		return changed;
	}

	// The numbers of a named value: a number, or an array of 1 to 4 numbers.
	std::optional<std::vector<float>> named_numbers(const json::value& value)
	{
		if (value.is_number()) {
			return std::vector<float>{ static_cast<float>(value.to_number<double>()) };
		}
		if (!value.is_array() || value.as_array().empty() || value.as_array().size() > 4 || !all_numbers(value.as_array())) {
			return std::nullopt;
		}
		std::vector<float> out;
		for (const json::value& item : value.as_array()) out.push_back(static_cast<float>(item.to_number<double>()));
		return out;
	}

	// A row per name of a keyed field (material uniforms, #1461), an editor by the count of numbers: a drag for 1 to 3, a colour
	// for 4. A null is a value taken away (the parent's or the shader's default stands); anything else is shown as it is.
	bool edit_named(const char* label, json::value& value, const std::string& pointer, const context& ctx)
	{
		if (!ImGui::TreeNodeEx(label, ImGuiTreeNodeFlags_DefaultOpen)) {
			return false;
		}
		std::vector<std::string> names;
		for (const auto& member : value.as_object()) names.emplace_back(member.key());
		bool changed = false;
		for (const std::string& name : names) {
			ImGui::PushID(name.c_str());
			json::value& item = value.as_object()[name];
			const named_value_hint hint = ctx.named_hint ? ctx.named_hint(name) : named_value_hint{};
			const std::string& shown_name = hint.label.empty() ? name : hint.label;
			const std::optional<std::vector<float>> numbers = named_numbers(item);
			// Only a value of the own data is a record to take out (the parent's value or the shader's default comes back); a
			// parent's is the parent's to undo.
			const std::string item_pointer = pointer + "/" + res::json_pointer_token(name);
			const auto draw_reset = [&] {
				if (!ctx.origin || !edt::schema_ui::set_here(*ctx.origin, item_pointer)) {
					return;
				}
				ImGui::SameLine();
				if (ImGui::SmallButton("Reset")) {
					ctx.origin->requests.resets.push_back(item_pointer);
				}
				if (ImGui::IsItemHovered()) {
					ImGui::SetTooltip("Takes this value out: the parent's or the shader's default is used.");
				}
				report_target(ctx, item_pointer + "#reset");
			};
			if (item.is_null()) {
				ImGui::TextDisabled("%s: taken away here, the shader's default is used", shown_name.c_str());
				draw_reset();
			} else if (!numbers) {
				ImGui::TextDisabled("%s: %s", shown_name.c_str(), json::serialize(item).c_str());
				draw_reset();
			} else {
				std::vector<float> edited = *numbers;
				const float low = hint.bounded ? static_cast<float>(hint.min) : 0.0f;
				const float high = hint.bounded ? static_cast<float>(hint.max) : 0.0f;
				const float speed = hint.step > 0.0 ? static_cast<float>(hint.step) : 0.01f;
				const std::string widget_label = shown_name + "##" + name;
				bool row = false;
				switch (edited.size()) {
				case 1: row = ImGui::DragFloat(widget_label.c_str(), edited.data(), speed, low, high); break;
				case 2: row = ImGui::DragFloat2(widget_label.c_str(), edited.data(), speed, low, high); break;
				case 3: row = ImGui::DragFloat3(widget_label.c_str(), edited.data(), speed, low, high); break;
				default: {
					if (!hint.color) {
						row = ImGui::DragFloat4(widget_label.c_str(), edited.data(), speed, low, high);
						break;
					}
					ImGuiColorEditFlags flags = ImGuiColorEditFlags_Float;
					if (hint.hdr) flags |= ImGuiColorEditFlags_HDR;
					row = ImGui::ColorEdit4(widget_label.c_str(), edited.data(), flags);
					break;
				}
				}
				draw_reset();
				if (row) {
					if (hint.bounded) edt::schema_ui::clamp_changed(edited, *numbers, low, high);
					if (edited.size() == 1) {
						item = edt::schema_ui::float_json(edited.front());
					} else {
						json::array array;
						for (const float number : edited) array.push_back(edt::schema_ui::float_json(number));
						item = std::move(array);
					}
					changed = true;
				}
			}
			if (const std::string warning = edt::schema_ui::value_warning(hint, numbers ? numbers->size() : 0); !warning.empty()) {
				ImGui::PushStyleColor(ImGuiCol_Text, colors_of(ctx).warning);
				ImGui::TextWrapped("%s", warning.c_str());
				ImGui::PopStyleColor();
			}
			ImGui::PopID();
		}
		ImGui::TreePop();
		return changed;
	}

	bool edit_argument_value(json::value& item, const std::string& item_pointer, const context& ctx)
	{
		using edt::schema_ui::argument_kind;
		const argument_kind kind = *edt::schema_ui::argument_kind_of(item);
		bool changed = false;
		constexpr const char* k_kinds[] = { "text", "integer", "real" };
		int chosen = static_cast<int>(kind);
		ImGui::SetNextItemWidth(edt::em(80.0f));
		if (ImGui::Combo("##kind", &chosen, k_kinds, static_cast<int>(std::size(k_kinds))) && chosen != static_cast<int>(kind)) {
			item = edt::schema_ui::with_argument_kind(item, static_cast<argument_kind>(chosen));
			changed = true;
		}
		report_target(ctx, item_pointer + "#kind");
		ImGui::SameLine();
		ImGui::SetNextItemWidth(edt::em(140.0f));
		if (changed) {
			ImGui::TextDisabled("%s", json::serialize(item).c_str());
		} else if (kind == argument_kind::text) {
			const std::string_view text = item.as_string();
			std::string typed{ text };
			const bool entered = ImGui::InputText("##value", &typed, ImGuiInputTextFlags_EnterReturnsTrue);
			if ((entered || ImGui::IsItemDeactivatedAfterEdit()) && typed != text) {
				item = json::string(typed);
				changed = true;
			}
		} else if (kind == argument_kind::integer) {
			std::int64_t number = item.to_number<std::int64_t>();
			if (ImGui::DragScalar("##value", ImGuiDataType_S64, &number, 1.0f)) {
				item = number;
				changed = true;
			}
		} else {
			double number = item.to_number<double>();
			if (ImGui::DragScalar("##value", ImGuiDataType_Double, &number, 0.01f, nullptr, nullptr, "%.3f") && std::isfinite(number)) {
				item = number;
				changed = true;
			}
		}
		report_target(ctx, item_pointer + "#value");
		return changed;
	}

	bool edit_arguments(const char* label, const desc::field_schema& field, json::value& value, const std::string& pointer,
		const context& ctx)
	{
		if (!ImGui::TreeNodeEx(label, ImGuiTreeNodeFlags_DefaultOpen)) {
			return false;
		}
		show_tooltip(field, edt::schema_ui::describe_widget(field, false, false));
		json::object& entries = value.as_object();
		std::vector<std::string> names;
		for (const auto& member : entries) names.emplace_back(member.key());
		bool changed = false;
		std::optional<std::string> remove;
		for (const std::string& name : names) {
			ImGui::PushID(name.c_str());
			json::value& item = entries[name];
			const std::string item_pointer = pointer + "/" + res::json_pointer_token(name);
			ImGui::AlignTextToFramePadding();
			ImGui::TextUnformatted(name.c_str());
			ImGui::SameLine();
			if (item.is_null()) {
				ImGui::TextDisabled("taken away here");
			} else {
				if (edt::schema_ui::argument_kind_of(item)) {
					changed |= edit_argument_value(item, item_pointer, ctx);
				} else {
					ImGui::TextDisabled("%s", json::serialize(item).c_str());
				}
				ImGui::SameLine();
				if (ImGui::SmallButton("x")) remove = name;
				report_target(ctx, item_pointer + "#remove");
			}
			if (ctx.origin && edt::schema_ui::set_here(*ctx.origin, item_pointer)) {
				ImGui::SameLine();
				if (ImGui::SmallButton("Reset")) ctx.origin->requests.resets.push_back(item_pointer);
				if (ImGui::IsItemHovered()) ImGui::SetTooltip("Takes this argument out: the parent's is used.");
				report_target(ctx, item_pointer + "#reset");
			}
			ImGui::PopID();
		}
		if (remove && entries.erase(*remove) > 0) changed = true;

		edt::schema_ui::map_edit_state scratch;
		edt::schema_ui::map_edit_state& state = ctx.map_state ? *ctx.map_state : scratch;
		std::string& fresh = state.new_keys[ImGui::GetID("new_argument")];
		std::vector<char> buffer(std::max<std::size_t>(fresh.size() + 64, edt::schema_ui::k_max_map_key + 1), '\0');
		std::copy(fresh.begin(), fresh.end(), buffer.begin());
		ImGui::SetNextItemWidth(edt::em(140.0f));
		const bool entered = ImGui::InputTextWithHint("##new_argument", "new argument", buffer.data(), buffer.size(),
			ImGuiInputTextFlags_EnterReturnsTrue);
		if (ImGui::IsItemEdited() || entered) fresh = buffer.data();
		report_target(ctx, pointer + "#new_key");
		ImGui::SameLine();
		const bool can_add = edt::schema_ui::map_key_problem(entries, fresh).empty() && !field.read_only;
		ImGui::BeginDisabled(!can_add);
		const bool clicked = ImGui::SmallButton("+");
		report_target(ctx, pointer + "#add");
		ImGui::EndDisabled();
		// `count` chooses the plural form, so it starts as the number it has to be.
		if ((clicked || entered) && can_add
			&& edt::schema_ui::add_map_key(entries, fresh, fresh == loc::k_count_argument ? json::value(1) : json::value(""))) {
			fresh.clear();
			changed = true;
		}
		ImGui::TreePop();
		return changed;
	}

	bool edit_json(const char* label, json::value& value, const context& ctx)
	{
		if (ctx.draw_json) {
			return ctx.draw_json(label, value);
		}
		ImGui::TextDisabled("%s: %s", label, json::serialize(value).c_str());
		return false;
	}

	bool edit_group(const char* label, const desc::field_schema& field, const widget_spec& spec, const desc::type_schema& nested,
		json::value& value, const std::string& pointer, const context& ctx, int depth)
	{
		bool changed = false;
		const bool open = ImGui::TreeNodeEx(label, ImGuiTreeNodeFlags_DefaultOpen);
		show_tooltip(field, spec);
		if (open) {
			if (depth < max_depth) {
				changed = draw_object(nested, value, pointer, ctx, depth + 1);
			}
			ImGui::TreePop();
		}
		return changed;
	}

	desc::field_schema list_element(const desc::field_schema& list, field_kind element_kind, std::size_t index)
	{
		desc::field_schema element;
		element.name = std::format("[{}]", index);
		element.key = std::format("/{}", index);
		element.kind = element_kind;
		element.ref_type = list.ref_type;
		element.range = list.range;
		element.color = list.color;
		element.degrees = list.degrees;
		element.read_only = list.read_only;
		element.filter = list.filter;
		return element;
	}

	// A structure row is a tree node whose ID holds its row number: after the items trade places, the open or closed state
	// has to trade with them, or the row that was open stays open at its old place with another item in it.
	ImGuiID row_node_id(const desc::field_schema& element, std::size_t index)
	{
		ImGui::PushID(static_cast<int>(index));
		const ImGuiID id = ImGui::GetID(edt::schema_ui::display_label(element).c_str());
		ImGui::PopID();
		return id;
	}

	void swap_row_open_state(const desc::field_schema& first, std::size_t first_index, const desc::field_schema& second, std::size_t second_index)
	{
		ImGuiStorage* storage = ImGui::GetStateStorage();
		const ImGuiID first_id = row_node_id(first, first_index);
		const ImGuiID second_id = row_node_id(second, second_index);
		const int first_open = storage->GetInt(first_id, 1);
		const int second_open = storage->GetInt(second_id, 1);
		storage->SetInt(first_id, second_open);
		storage->SetInt(second_id, first_open);
	}

	bool edit_list(const char* label, const desc::field_schema& field, const widget_spec& spec, json::value& value,
		const std::string& pointer, const context& ctx, int depth)
	{
		json::array& array = value.as_array();
		const std::string header = std::format("{} ({} items)", label, array.size());
		const bool open = ImGui::TreeNodeEx("list", ImGuiTreeNodeFlags_DefaultOpen, "%s", header.c_str());
		show_tooltip(field, spec);
		if (!open) {
			return false;
		}
		bool changed = false;
		const field_kind element_kind = field.element == field_kind::array ? field_kind::custom : field.element;
		// A list is overridden whole (a merge patch replaces an array): its items carry no marks of their own.
		context item_ctx = ctx;
		item_ctx.origin = nullptr;
		edt::schema_ui::map_edit_state scratch;
		edt::schema_ui::map_edit_state& state = ctx.map_state ? *ctx.map_state : scratch;
		std::size_t& page_start = state.list_pages[ImGui::GetID("list_page")];
		page_start = edt::schema_ui::list_page_start(array.size(), page_start);
		if (array.size() > edt::schema_ui::k_list_page_size) {
			ImGui::BeginDisabled(page_start == 0);
			if (ImGui::SmallButton("< Prev")) {
				page_start -= edt::schema_ui::k_list_page_size;
			}
			report_target(ctx, pointer + "#prev");
			ImGui::EndDisabled();
			ImGui::SameLine();
			const std::size_t page_end = std::min(array.size(), page_start + edt::schema_ui::k_list_page_size);
			ImGui::TextDisabled("%zu-%zu of %zu", page_start + 1, page_end, array.size());
			ImGui::SameLine();
			ImGui::BeginDisabled(page_end >= array.size());
			if (ImGui::SmallButton("Next >")) {
				page_start += edt::schema_ui::k_list_page_size;
			}
			report_target(ctx, pointer + "#next");
			ImGui::EndDisabled();
		}
		std::optional<std::size_t> remove;
		std::optional<std::pair<std::size_t, std::size_t>> move;
		const std::size_t first = page_start;
		const std::size_t last = std::min(array.size(), first + edt::schema_ui::k_list_page_size);
		for (std::size_t i = first; i < last; ++i) {
			ImGui::PushID(static_cast<int>(i));
			const desc::field_schema element = list_element(field, element_kind, i);
			// The buttons come first: a row whose widget is wide would push them out of a narrow window.
			ImGui::BeginDisabled(field.read_only || i == 0);
			if (ImGui::SmallButton("^")) {
				move = std::pair{ i, i - 1 };
			}
			report_target(ctx, pointer + element.key + "#up");
			ImGui::EndDisabled();
			ImGui::SameLine();
			ImGui::BeginDisabled(field.read_only || i + 1 >= array.size());
			if (ImGui::SmallButton("v")) {
				move = std::pair{ i, i + 1 };
			}
			report_target(ctx, pointer + element.key + "#down");
			ImGui::EndDisabled();
			ImGui::SameLine();
			if (ImGui::SmallButton("x")) {
				remove = i;
			}
			report_target(ctx, pointer + element.key + "#remove");
			ImGui::SameLine();
			if (depth < max_depth) {
				changed |= draw_field(element, array[i], pointer + element.key, item_ctx, depth + 1);
			}
			if (const std::string problem = edt::schema_ui::list_item_problem(field, array[i], ctx.registry); !problem.empty()) {
				ImGui::PushStyleColor(ImGuiCol_Text, colors_of(ctx).error);
				ImGui::TextWrapped("%s", problem.c_str());
				ImGui::PopStyleColor();
			}
			ImGui::PopID();
		}
		if (move && edt::schema_ui::move_list_item(array, move->first, move->second)) {
			swap_row_open_state(list_element(field, element_kind, move->first), move->first, list_element(field, element_kind, move->second), move->second);
			page_start = edt::schema_ui::list_page_start(array.size(), move->second);
			changed = true;
		}
		if (remove && *remove < array.size()) {
			array.erase(array.begin() + static_cast<std::ptrdiff_t>(*remove));
			changed = true;
		}
		if (ImGui::SmallButton("+ Add")) {
			array.push_back(zero_of(element_kind, field.ref_type, ctx.registry, depth));
			page_start = edt::schema_ui::list_page_start(array.size(), array.size() - 1);
			changed = true;
		}
		report_target(ctx, pointer + "#add");
		ImGui::TreePop();
		return changed;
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

	bool edit_map(const char* label, const desc::field_schema& field, const widget_spec& spec, json::value& value,
		const std::string& pointer, const context& ctx, int depth)
	{
		json::object& entries = value.as_object();
		const std::string header = std::format("{} ({} keys)", label, entries.size());
		const bool open = ImGui::TreeNodeEx("map", ImGuiTreeNodeFlags_DefaultOpen, "%s", header.c_str());
		show_tooltip(field, spec);
		if (!open) {
			return false;
		}
		edt::schema_ui::map_edit_state scratch;
		edt::schema_ui::map_edit_state& state = ctx.map_state ? *ctx.map_state : scratch;
		const field_kind element_kind = field.element == field_kind::array || field.element == field_kind::map ? field_kind::custom : field.element;
		bool changed = false;
		std::vector<std::string> keys;
		keys.reserve(entries.size());
		for (const auto& entry : entries) {
			keys.emplace_back(entry.key());
		}
		std::optional<std::string> remove;
		std::optional<std::pair<std::string, std::string>> rename;
		const std::size_t shown = std::min(keys.size(), max_listed);
		for (std::size_t i = 0; i < shown; ++i) {
			const std::string& key = keys[i];
			// By the key, not the row's place: a map that changes under the person (a parent read again, an undo) keeps each
			// text field with its own key.
			ImGui::PushID(key.c_str());
			std::vector<char> buffer(std::max<std::size_t>(key.size() + 64, edt::schema_ui::k_max_map_key + 1), '\0');
			std::copy(key.begin(), key.end(), buffer.begin());
			ImGui::SetNextItemWidth(edt::em(140.0f));
			const bool entered = ImGui::InputText("##key", buffer.data(), buffer.size(), ImGuiInputTextFlags_EnterReturnsTrue);
			const ImGuiID row = ImGui::GetItemID();
			report_target(ctx, pointer + "/" + escaped_token(key) + "#key");
			if (ImGui::IsItemActivated()) {
				state.rename_errors.erase(row);
			}
			if ((entered || ImGui::IsItemDeactivatedAfterEdit()) && buffer.data() != key) {
				rename = std::pair{ key, std::string(buffer.data()) };
				if (const std::string problem = edt::schema_ui::map_key_problem(entries, rename->second); !problem.empty()) {
					state.rename_errors[row] = problem;
					rename.reset();
				} else {
					state.rename_errors.erase(row);
				}
			}
			ImGui::SameLine();
			desc::field_schema element;
			element.name = key;
			element.key = "/" + escaped_token(key);
			element.kind = element_kind;
			element.ref_type = field.ref_type;
			element.range = field.range;
			element.color = field.color;
			element.degrees = field.degrees;
			element.read_only = field.read_only;
			element.filter = field.filter;
			if (depth < max_depth) {
				changed |= draw_field(element, entries[key], pointer + element.key, ctx, depth + 1);
			}
			ImGui::SameLine();
			if (ImGui::SmallButton("x")) {
				remove = key;
			}
			report_target(ctx, pointer + element.key + "#remove");
			if (const auto refused = state.rename_errors.find(row); refused != state.rename_errors.end()) {
				ImGui::PushStyleColor(ImGuiCol_Text, colors_of(ctx).error);
				ImGui::TextWrapped("%s", refused->second.c_str());
				ImGui::PopStyleColor();
			}
			ImGui::PopID();
		}
		if (keys.size() > shown) {
			ImGui::TextDisabled("... and %zu more keys", keys.size() - shown);
		}
		if (remove && entries.erase(*remove) > 0) {
			changed = true;
		}
		if (rename && edt::schema_ui::rename_map_key(entries, rename->first, rename->second)) {
			changed = true;
		}

		std::string& fresh = state.new_keys[ImGui::GetID("new_key")];
		std::vector<char> buffer(std::max<std::size_t>(fresh.size() + 64, edt::schema_ui::k_max_map_key + 1), '\0');
		std::copy(fresh.begin(), fresh.end(), buffer.begin());
		ImGui::SetNextItemWidth(edt::em(140.0f));
		const bool entered = ImGui::InputTextWithHint("##new_key", "new key", buffer.data(), buffer.size(), ImGuiInputTextFlags_EnterReturnsTrue);
		if (ImGui::IsItemEdited() || entered) {
			fresh = buffer.data();
		}
		report_target(ctx, pointer + "#new_key");
		ImGui::SameLine();
		const std::string problem = edt::schema_ui::map_key_problem(entries, fresh);
		const bool can_add = problem.empty() && !field.read_only;
		ImGui::BeginDisabled(!can_add);
		const bool clicked = ImGui::SmallButton("+ Add");
		report_target(ctx, pointer + "#add");
		ImGui::EndDisabled();
		if ((clicked || entered) && can_add
			&& edt::schema_ui::add_map_key(entries, fresh, zero_of(element_kind, field.ref_type, ctx.registry, depth))) {
			fresh.clear();
			changed = true;
		}
		if (!fresh.empty() && !problem.empty()) {
			ImGui::SameLine();
			ImGui::TextDisabled("%s", problem.c_str());
		}
		ImGui::TreePop();
		return changed;
	}

	bool draw_field(const desc::field_schema& field, json::value& value, const std::string& pointer, const context& ctx, int depth,
		std::string_view owner)
	{
		const desc::enum_schema* enumeration = enum_of(field, ctx.registry);
		const desc::type_schema* nested = nested_of(field, ctx.registry);
		widget_spec spec = edt::schema_ui::describe_widget(field, enumeration != nullptr, nested != nullptr);
		if (spec.kind == widget::hidden) {
			return false;
		}
		const bool null_form = enumeration && enumeration->null_value && field.write == desc::write_policy::null_if_empty;
		const bool null_combo = spec.kind == widget::combo && null_form && value.is_null();
		if (!null_combo && !suits(field, spec.kind, value)) {
			spec.kind = widget::json;
		}
		if (ctx.on_field) {
			ctx.on_field(pointer, spec.kind);
		}

		const std::string label = edt::schema_ui::display_label(field);
		ctx.label_clicked = false;
		bool changed = false;
		draw_origin_mark(ctx, field, pointer, &value);
		if (spec.disabled) {
			ImGui::BeginDisabled();
		}
		switch (spec.kind) {
		case widget::checkbox:
			changed = edit_bool(label.c_str(), value);
			report_target(ctx, pointer + "#value");
			break;
		case widget::integer:
			changed = edit_integer(label.c_str(), field, spec, value);
			report_target(ctx, pointer + "#value");
			break;
		case widget::real:
			changed = edit_real(label.c_str(), field, spec, value);
			report_target(ctx, pointer + "#value");
			break;
		case widget::vector: changed = edit_vector(label.c_str(), spec, value); break;
		case widget::color: changed = edit_color(label.c_str(), value); break;
		case widget::combo: changed = edit_combo(label.c_str(), *enumeration, value, null_form, pointer, ctx); break;
		case widget::text: changed = edit_text(label.c_str(), field, pointer, false, value, ctx, edt::schema_ui::multiline_text(owner, field.key)); break;
		case widget::asset: changed = edit_text(label.c_str(), field, pointer, true, value, ctx); break;
		case widget::group: changed = edit_group(label.c_str(), field, spec, *nested, value, pointer, ctx, depth); break;
		case widget::list: changed = edit_list(label.c_str(), field, spec, value, pointer, ctx, depth); break;
		case widget::map: changed = edit_map(label.c_str(), field, spec, value, pointer, ctx, depth); break;
		case widget::label: {
			// The inline data of an old mesh is megabytes of numbers: a range or an array is summed up, never printed.
			const std::string text = field.kind == field_kind::binary_ref ? edt::schema_ui::binary_ref_summary(value) : json::serialize(value);
			ImGui::TextDisabled("%s: %s", label.c_str(), text.c_str());
			break;
		}
		case widget::json: changed = edit_json(label.c_str(), value, ctx); break;
		case widget::named: changed = edit_named(label.c_str(), value, pointer, ctx); break;
		case widget::arguments: changed = edit_arguments(label.c_str(), field, value, pointer, ctx); break;
		case widget::hidden: break;
		}
		if (spec.disabled) {
			ImGui::EndDisabled();
		}
		if (ctx.field_menu && spec.kind != widget::group && spec.kind != widget::list && spec.kind != widget::map
			&& spec.kind != widget::named) {
			// A text field has its label noted where it is drawn: buttons may follow it.
			if (spec.kind != widget::text && spec.kind != widget::asset) {
				ctx.label_clicked = edt::schema_ui::label_right_clicked(label.c_str());
			}
			const std::string menu = pointer + "#menu";
			if (ctx.label_clicked) ImGui::OpenPopup(menu.c_str());
			if (ImGui::BeginPopup(menu.c_str())) {
				ctx.field_menu(pointer);
				ImGui::EndPopup();
			}
		}
		if (spec.kind != widget::group && spec.kind != widget::list && spec.kind != widget::map) {
			show_tooltip(field, spec);
		}
		return changed;
	}
}

std::optional<edt::schema_ui::argument_kind> edt::schema_ui::argument_kind_of(const json::value& value)
{
	if (value.is_string()) return argument_kind::text;
	if (value.is_int64()) return argument_kind::integer;
	if (value.is_uint64() && std::in_range<std::int64_t>(value.as_uint64())) return argument_kind::integer;
	if (value.is_double()) return argument_kind::real;
	return std::nullopt;
}

json::value edt::schema_ui::with_argument_kind(const json::value& value, argument_kind kind)
{
	double number = 0.0;
	if (const json::string* text = value.if_string()) {
		std::int64_t whole = 0;
		const auto [last, failed] = std::from_chars(text->data(), text->data() + text->size(), whole);
		if (kind == argument_kind::integer && failed == std::errc{} && last == text->data() + text->size()) return json::value(whole);
		const auto [end, error] = std::from_chars(text->data(), text->data() + text->size(), number);
		if (error != std::errc{} || end != text->data() + text->size() || !std::isfinite(number)) number = 0.0;
	} else if (value.is_number()) {
		number = value.to_number<double>();
	}
	switch (kind) {
	case argument_kind::text:
		if (value.is_string()) return value;
		if (value.is_double()) return json::string(std::format("{}", number));
		return json::string(value.is_number() ? json::serialize(value) : std::string{});
	case argument_kind::integer: {
		if (argument_kind_of(value) == argument_kind::integer) return value;
		constexpr double k_limit = 9223372036854775808.0;
		return json::value(number >= -k_limit && number < k_limit ? static_cast<std::int64_t>(std::llround(number)) : std::int64_t{ 0 });
	}
	case argument_kind::real: return json::value(number);
	}
	return value;
}

bool edt::schema_ui::label_right_clicked(const char* label)
{
	const float width = ImGui::CalcTextSize(label, nullptr, true).x;
	const ImVec2 min = ImGui::GetItemRectMin();
	const ImVec2 max = ImGui::GetItemRectMax();
	return width > 0.0f && ImGui::IsMouseReleased(ImGuiMouseButton_Right) && ImGui::IsWindowHovered()
		&& ImGui::IsMouseHoveringRect({ max.x - width, min.y }, max);
}

edt::schema_ui::widget_spec edt::schema_ui::describe_widget(const desc::field_schema& field, bool enum_known, bool nested_known)
{
	widget_spec spec;
	spec.disabled = field.read_only;
	spec.degrees = field.degrees;
	if (field.range) {
		spec.bounded = field.range->max > field.range->min;
		spec.min = field.range->min;
		spec.max = field.range->max;
		spec.speed = field.range->step;
	}

	// A key that is only read (write = never) is never saved again, so an edit of it would be lost: not shown.
	if (field.editor_hidden || field.write == desc::write_policy::never) {
		spec.kind = widget::hidden;
		return spec;
	}
	switch (field.kind) {
	case field_kind::boolean: spec.kind = widget::checkbox; break;
	case field_kind::i32:
	case field_kind::u32:
	case field_kind::i64:
	case field_kind::u64: spec.kind = widget::integer; break;
	case field_kind::f32:
	case field_kind::f64: spec.kind = widget::real; break;
	case field_kind::vec2:
	case field_kind::vec3:
	case field_kind::vec4:
		spec.kind = field.color && field.kind != field_kind::vec2 ? widget::color : widget::vector;
		break;
	case field_kind::quat: spec.kind = widget::vector; break;
	case field_kind::color: spec.kind = widget::color; break;
	case field_kind::string: spec.kind = widget::text; break;
	case field_kind::res_tag:
	case field_kind::desc_ref: spec.kind = widget::asset; break;
	case field_kind::enumeration: spec.kind = enum_known ? widget::combo : widget::json; break;
	case field_kind::node_ref:
	case field_kind::entity: spec.kind = widget::label; break;
	case field_kind::structure: spec.kind = nested_known ? widget::group : widget::json; break;
	case field_kind::array: spec.kind = widget::list; break;
	case field_kind::map: spec.kind = widget::map; break;
	case field_kind::custom:
		if (field.keyed) spec.kind = field.free_json ? widget::arguments : widget::named;
		else spec.kind = widget::json;
		break;
	// Written only by saving the mesh with its binary file.
	case field_kind::binary_ref:
		spec.kind = widget::label;
		spec.disabled = true;
		break;
	}

	if (spec.kind == widget::real || spec.kind == widget::vector) {
		int digits = 3;
		if (spec.speed >= 1.0) {
			digits = 0;
		} else if (spec.speed > 0.0) {
			digits = std::min(6, static_cast<int>(std::ceil(-std::log10(spec.speed) - 1e-9)) + 1);
		}
		spec.format = std::format("%.{}f", digits);
		if (spec.degrees) {
			spec.format += " deg";
		}
	}
	return spec;
}

std::string edt::schema_ui::tag_text_problem(std::string_view text)
{
	const res::tag tag{ text };
	if (text.empty() || !tag.protocol().empty()) {
		return {};
	}
	return res::no_protocol_reason(tag);
}

edt::schema_ui::drop_outcome edt::schema_ui::resolve_drop(const desc::field_schema& field, std::string_view path, const edt::picker::catalog* catalog)
{
	const edt::picker::verdict answer = edt::picker::judge_drop(edt::picker::filter_of(field), path, catalog);
	drop_outcome out;
	if (answer.outcome == edt::picker::verdict::result::rejected) {
		out.refusal = std::format("'{}' {}", path, answer.reason);
		return out;
	}
	out.value = json::string(res::tag::make(path).string());
	if (answer.outcome == edt::picker::verdict::result::unknown) {
		out.note = std::format("'{}' {}", path, answer.reason);
	}
	return out;
}

bool edt::schema_ui::draw_picker_popup(const edt::picker::filter& wanted, const edt::picker::catalog& catalog, map_edit_state& state,
	std::uint32_t field_id, json::value& value, const std::function<void(std::string_view path)>& on_row)
{
	constexpr std::size_t k_picker_rows = 200;
	if (!ImGui::BeginPopup(k_picker_popup)) {
		return false;
	}
	std::string& query = state.picker_queries[field_id];
	std::shared_ptr<edt::picker::page_cache>& cache = state.picker_pages[field_id];
	if (!cache) {
		cache = std::make_shared<edt::picker::page_cache>();
	}
	bool picked = false;
	if (ImGui::IsWindowAppearing()) {
		query.clear();
		ImGui::SetKeyboardFocusHere();
	}
	std::vector<char> buffer(std::max<std::size_t>(query.size() + 64, 256), '\0');
	std::copy(query.begin(), query.end(), buffer.begin());
	ImGui::SetNextItemWidth(edt::em(360.0f));
	if (ImGui::InputTextWithHint("##query", "search", buffer.data(), buffer.size())) {
		query = buffer.data();
	}
	const edt::picker::candidates_page& page = edt::picker::cached_candidates(*cache, catalog, wanted, query, k_picker_rows);
	if (page.unread > 0) {
		ImGui::TextDisabled("%zu files, %zu descs not read yet", page.total, page.unread);
	} else {
		ImGui::TextDisabled("%zu files", page.total);
	}
	if (ImGui::BeginChild("##list", ImVec2(edt::em(420.0f), edt::em(260.0f)))) {
		for (std::size_t i = 0; i < page.items.size(); ++i) {
			const edt::asset_record& record = *page.items[i].record;
			const std::string what = record.desc_type ? *record.desc_type : record.type;
			const std::string row = std::format("{}   [{}] {}", record.path.relative(), what, page.items[i].layer_label);
			ImGui::PushID(static_cast<int>(i));
			if (ImGui::Selectable(row.c_str())) {
				value = edt::picker::reference_value(record);
				picked = true;
				ImGui::CloseCurrentPopup();
			}
			if (on_row) {
				on_row(record.path.relative());
			}
			ImGui::PopID();
		}
		if (page.total > page.items.size()) {
			ImGui::TextDisabled("... %zu more: type to narrow the list", page.total - page.items.size());
		}
	}
	ImGui::EndChild();
	ImGui::EndPopup();
	return picked;
}

bool edt::schema_ui::multiline_text(std::string_view type_name, std::string_view key)
{
	struct hint
	{
		std::string_view type_name;
		std::string_view key;
	};
	static constexpr hint k_hints[] = {
		{ "text_desc", "/text" },
	};
	return std::ranges::any_of(k_hints, [&](const hint& item) { return item.type_name == type_name && item.key == key; });
}

std::string edt::schema_ui::display_label(const desc::field_schema& field)
{
	std::string text = field.name;
	if (text.empty()) {
		text = field.key;
		if (const auto slash = text.rfind('/'); slash != std::string::npos) {
			text.erase(0, slash + 1);
		}
	}
	if (text.starts_with("m_")) {
		text.erase(0, 2);
	}
	std::ranges::replace(text, '_', ' ');
	if (!text.empty()) {
		text[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(text[0])));
	}
	return text;
}

std::size_t edt::schema_ui::list_page_start(std::size_t count, std::size_t index)
{
	if (count == 0) {
		return 0;
	}
	const std::size_t last_item = count - 1;
	return std::min(index, last_item) / k_list_page_size * k_list_page_size;
}

bool edt::schema_ui::move_list_item(json::array& items, std::size_t from, std::size_t to)
{
	if (from >= items.size() || to >= items.size() || from == to) {
		return false;
	}
	json::value moved = std::move(items[from]);
	items.erase(items.begin() + static_cast<std::ptrdiff_t>(from));
	items.insert(items.begin() + static_cast<std::ptrdiff_t>(to), std::move(moved));
	return true;
}

std::string edt::schema_ui::list_item_problem(const desc::field_schema& field, const json::value& item, const desc::schema_registry& registry)
{
	if (field.kind != field_kind::array || field.element != field_kind::structure) {
		return {};
	}
	const desc::type_schema* nested = registry.find(field.ref_type);
	if (!nested) {
		return {};
	}
	if (!item.is_object()) {
		return std::format("expected an object of '{}'", field.ref_type);
	}
	const desc::override_failure failure = desc::check_override_object(*nested, item.as_object(), nullptr, &registry);
	switch (failure.status) {
	case desc::override_status::valid: return {};
	case desc::override_status::stale: return std::format("{}: no such field", failure.pointer);
	case desc::override_status::bad_value: {
		const std::string expected = desc::override_expectation(*nested, failure, &registry);
		return expected.empty() ? std::format("{}: the value does not fit", failure.pointer) : std::format("{}: expected {}", failure.pointer, expected);
	}
	}
	return {};
}

std::string edt::schema_ui::map_key_problem(const json::object& entries, std::string_view key)
{
	if (key.empty()) return "a key cannot be empty";
	if (key.size() > k_max_map_key) return std::format("a key is at most {} bytes", k_max_map_key);
	if (entries.contains(key)) return std::format("'{}' is taken", key);
	return {};
}

bool edt::schema_ui::add_map_key(json::object& entries, std::string_view key, json::value value)
{
	if (!map_key_problem(entries, key).empty()) return false;
	entries.emplace(key, std::move(value));
	return true;
}

bool edt::schema_ui::rename_map_key(json::object& entries, std::string_view from, std::string_view to)
{
	if (!entries.contains(from)) return false;
	if (from == to) return true;
	if (!map_key_problem(entries, to).empty()) return false;
	json::object renamed;
	for (auto& entry : entries) {
		if (entry.key() == from) renamed.emplace(to, std::move(entry.value()));
		else renamed.emplace(entry.key(), std::move(entry.value()));
	}
	entries = std::move(renamed);
	return true;
}

std::string edt::schema_ui::binary_ref_summary(const json::value& value)
{
	if (value.is_array()) {
		return std::format("inline, {} values", value.as_array().size());
	}
	if (value.is_null()) {
		return "no range";
	}
	std::string error;
	const std::optional<res::binary_range> range = res::binary_range_from_json(value, error);
	if (!range) {
		return "not a range";
	}
	return std::format("{} bytes, {}, sha256 {}", range->size, range->layout, std::string_view{ range->sha256 }.substr(0, 12));
}

json::value edt::schema_ui::zero_value(const desc::field_schema& field, const desc::schema_registry& registry)
{
	return zero_of(field.kind, field.ref_type, registry, 0);
}

json::value edt::schema_ui::null_reads_as(const desc::field_schema& field, const desc::schema_registry& registry)
{
	// As the read does (desc_schema_ops.cpp, desc_describe_ops.h): nullopt, an empty entity, or the empty value of a field
	// that writes null for empty, before any default.
	if (field.nullable || field.kind == field_kind::entity) {
		return json::value();
	}
	if (field.write == desc::write_policy::null_if_empty) {
		switch (field.kind) {
		case field_kind::res_tag:
		case field_kind::string:
		case field_kind::desc_ref: return json::string();
		case field_kind::array: return json::array();
		case field_kind::enumeration: {
			// the combo shows the enum's null_value from the null itself
			const desc::enum_schema* enumeration = field.ref_type.empty() ? nullptr : registry.find_enum(field.ref_type);
			if (enumeration && enumeration->null_value) {
				return json::value();
			}
			break;
		}
		default: break;
		}
	}
	return field.default_value.is_null() ? zero_value(field, registry) : field.default_value;
}

bool edt::schema_ui::unset_changes_value(const desc::field_schema& field, const json::value& shown, const desc::schema_registry& registry)
{
	if (!field.optional) {
		return false;
	}
	const json::value read = null_reads_as(field, registry);
	return read.is_null() ? !shown.is_null() : !same_value(read, shown);
}

json::value edt::schema_ui::defaults_json(const desc::type_schema& schema, const desc::schema_registry& registry, bool fill_missing)
{
	return defaults_impl(schema, registry, 0, fill_missing);
}

json::value edt::schema_ui::compose(const desc::type_schema& schema, const desc::schema_registry& registry,
	std::initializer_list<const json::object*> layers, bool fill_missing)
{
	json::value result = defaults_json(schema, registry, fill_missing);
	for (const json::object* layer : layers) {
		if (!layer) {
			continue;
		}
		json::value copy(*layer);
		resolve_aliases(schema, copy);
		override_edit::merge_layer(registry, schema, result.as_object(), copy.as_object());
	}
	drop_null_keys(schema, registry, result, 0);
	return result;
}

bool edt::schema_ui::draw_fields(const desc::type_schema& schema, json::value& object, const context& ctx)
{
	bool changed = draw_object(schema, object, std::string(), ctx, 0);
	if (ctx.origin && !ctx.origin->requests.unsets.empty()) {
		changed |= apply_unsets(object, ctx.origin->requests.unsets);
		ctx.origin->requests.unsets.clear();
	}
	return changed;
}

bool edt::schema_ui::set_here(const field_origin& origin, std::string_view pointer)
{
	return desc::json_pointer_get(origin.own, pointer) != nullptr;
}

edt::schema_ui::value_source edt::schema_ui::source_of(const field_origin& origin, std::string_view pointer)
{
	if (set_here(origin, pointer)) {
		return value_source::set_here;
	}
	if (origin.has_parent) {
		const json::value* held = desc::json_pointer_get(origin.parent, pointer);
		if (held && !held->is_null()) {
			return value_source::inherited;
		}
	}
	return value_source::schema_default;
}

std::string edt::schema_ui::source_text(const field_origin& origin, std::string_view pointer)
{
	switch (source_of(origin, pointer)) {
	case value_source::set_here: return "set here";
	case value_source::inherited: {
		// The level that really sets the value: the nearest one that has it.
		std::string name = origin.inherited_from;
		for (const origin_layer& layer : origin.layers) {
			const json::value* held = desc::json_pointer_get(layer.data, pointer);
			if (held && !held->is_null()) {
				name = layer.name;
				break;
			}
		}
		return name.empty() ? std::string{ "inherited" } : "inherited from " + name;
	}
	case value_source::schema_default: break;
	}
	return "schema default";
}

bool edt::schema_ui::apply_unsets(json::value& shown, const std::vector<std::string>& pointers)
{
	bool changed = false;
	for (const std::string& pointer : pointers) {
		changed |= desc::json_pointer_remove(shown, pointer);
	}
	return changed;
}

std::size_t edt::schema_ui::apply_resets(json::object& own, const desc::type_schema& schema, const std::vector<std::string>& pointers)
{
	json::value holder(own);
	std::size_t removed = 0;
	for (const std::string& pointer : pointers) {
		if (!desc::json_pointer_remove(holder, pointer)) {
			continue;
		}
		++removed;
		prune_empty_parents(holder, pointer);
		for (const auto& field : schema.fields) {
			if (field.key != pointer) {
				continue;
			}
			for (const auto& alias : field.read_aliases) {
				if (desc::json_pointer_remove(holder, alias)) {
					prune_empty_parents(holder, alias);
				}
			}
		}
	}
	if (removed > 0) {
		own = std::move(holder.as_object());
	}
	return removed;
}

std::string edt::schema_ui::value_warning(const named_value_hint& hint, std::size_t count)
{
	if (!hint.warning.empty()) return hint.warning;
	if (hint.components == 0 || count == 0 || count == hint.components) return {};
	return std::format("The shader declares {} number{}: it uses its default, not these {}.", hint.components,
		hint.components == 1 ? "" : "s", count);
}

void edt::schema_ui::clamp_changed(std::vector<float>& edited, const std::vector<float>& before, float low, float high)
{
	for (std::size_t i = 0; i < edited.size(); ++i) {
		if (i < before.size() && edited[i] == before[i]) continue;
		edited[i] = std::clamp(edited[i], low, high);
	}
}

json::value edt::schema_ui::float_json(float value)
{
	return json::value(desc::float_json_number(value));
}

std::size_t edt::schema_ui::apply_edit(json::object& overrides, const desc::type_schema& schema, const desc::schema_registry& registry,
	const json::value& base, const json::value& before, const json::value& after, const json::value* shown_base)
{
	// A map has no key without a name: the read would throw the whole map away, so nothing of this edit is written.
	for (const auto& field : schema.fields) {
		const json::value* held = field.kind == field_kind::map ? desc::json_pointer_get(after, field.key) : nullptr;
		if (held && held->is_object() && held->as_object().contains("")) {
			egLOG_WARN("editor", "the map '{}' has a key with no name: the edit is not written", field.name);
			return 0;
		}
	}
	const std::vector<desc::json_change> changes = desc::diff(schema, before, after, &registry);
	if (changes.empty()) {
		return 0;
	}
	json::value holder(overrides); // a copy: `overrides` stays intact if anything below throws
	for (const auto& change : changes) {
		const json::value* inherited = desc::json_pointer_get(base, change.pointer);
		const json::value* shown = shown_base ? desc::json_pointer_get(*shown_base, change.pointer) : inherited;
		// A null is a removal: of a key the parent has (kept as the record), or of one that is only here (no record at all) -
		// unless the null is a value of the field and it has a default of its own: without the record the read gives that,
		// not the null. Where a null reads as the default anyway, a record of it would change nothing (#861).
		const desc::field_schema* field = field_at(schema, registry, change.pointer);
		const bool null_is_kept = field && field->nullable && !field->default_value.is_null();
		const bool removes_own = change.value.is_null() && (!inherited || inherited->is_null())
			&& (!shown || shown->is_null()) && !null_is_kept;
		const bool null_reads_default = change.value.is_null() && field && field->optional && !field->nullable;
		const json::value read = null_reads_default ? null_reads_as(*field, registry) : change.value;
		if (removes_own || (inherited && same_value(*inherited, read) && shown && same_value(*shown, read))) {
			if (desc::json_pointer_remove(holder, change.pointer)) {
				prune_empty_parents(holder, change.pointer);
			}
			// the field is inherited again, so its legacy keys must not keep an older value alive
			for (const auto& field : schema.fields) {
				if (field.key != change.pointer) {
					continue;
				}
				for (const auto& alias : field.read_aliases) {
					if (desc::json_pointer_remove(holder, alias)) {
						prune_empty_parents(holder, alias);
					}
				}
			}
		} else {
			desc::json_pointer_set(holder, change.pointer, change.value);
		}
	}
	overrides = std::move(holder.as_object());
	return changes.size();
}

bool edt::schema_ui::edit_component(const desc::type_schema& schema, const desc::schema_registry& registry, const boost::json::object* parent,
	boost::json::object& overrides, const std::function<bool(boost::json::value& shown)>& draw,
	const boost::json::object* kept_against)
{
	// base: what the component has without its own data; before/after: what the user sees before and after the edit.
	const boost::json::value base = compose(schema, registry, { kept_against ? kept_against : parent }, false);
	const boost::json::value shown_base =
		kept_against ? compose(schema, registry, { parent }, false) : boost::json::value{};
	const boost::json::value before = compose(schema, registry, { parent, &overrides });
	boost::json::value after = before;
	if (!draw(after))
		return false;
	return apply_edit(overrides, schema, registry, base, before, after, kept_against ? &shown_base : nullptr) > 0;
}

bool edt::schema_ui::edit_component_marked(const desc::type_schema& schema, const desc::schema_registry& registry, const boost::json::object* parent,
	boost::json::object& overrides, std::string inherited_from, const std::vector<parent_layer>& layers,
	const std::function<bool(boost::json::value& shown, const field_origin& origin)>& draw,
	const boost::json::object* kept_against)
{
	const boost::json::value base = compose(schema, registry, { kept_against ? kept_against : parent }, false);
	const boost::json::value shown_base =
		kept_against ? compose(schema, registry, { parent }, false) : boost::json::value{};
	const boost::json::value before = compose(schema, registry, { parent, &overrides });
	boost::json::value after = before;
	field_origin origin;
	origin.own = overrides;
	origin.has_parent = parent != nullptr;
	if (parent) origin.parent = *parent;
	origin.inherited_from = std::move(inherited_from);
	for (const parent_layer& layer : layers) {
		origin.layers.push_back({ layer.name, layer.data ? boost::json::value(*layer.data) : boost::json::value() });
	}
	const bool drawn = draw(after, origin);
	const std::size_t written =
		drawn ? apply_edit(overrides, schema, registry, base, before, after, kept_against ? &shown_base : nullptr) : 0;
	const std::size_t reset = apply_resets(overrides, schema, origin.requests.resets);
	origin.requests.resets.clear();
	return written > 0 || reset > 0;
}
