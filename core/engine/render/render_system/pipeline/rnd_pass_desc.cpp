#include <snk/render/rnd_pass_desc.h>
#include <snk/desc/desc_schema_ops.h>
#include <snk/desc/desc_system.h>

#include <charconv>
#include <cmath>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

namespace
{
	bool is_finite_number(const json::value& v)
	{
		return v.is_number() && std::isfinite(v.to_number<double>());
	}

	// What is wrong with a param of a pass of an engine type: the pointer and the message. The schema of a module's type judges its own.
	std::optional<std::pair<std::string, std::string>> param_problem(std::string_view primitive, std::string_view name,
		const rnd::pass_param_value& value)
	{
		if (rnd::is_module_pass_type(primitive) || value.numbers() || !value.setting().empty()) {
			return std::nullopt;
		}
		return std::pair{ "/params/" + res::json_pointer_token(name), std::format("param '{}' is a number, a list of 1 to 4 numbers or {{\"setting\": name}}", name) };
	}
}

json::object rnd::normalize_pass_json(const json::object& data)
{
	json::object out = data;

	if (json::value* inputs_val = out.if_contains("inputs"); inputs_val && inputs_val->is_array()) {
		json::array norm_inputs;
		norm_inputs.reserve(inputs_val->as_array().size());
		for (const json::value& elem : inputs_val->as_array()) {
			if (elem.is_string()) {
				norm_inputs.push_back(json::object{ { "name", elem } });
			} else if (elem.is_object()) {
				json::object obj = elem.as_object();
				if (!obj.contains("name") && obj.contains("target")) {
					obj["name"] = obj.at("target");
					obj.erase("target");
				}
				norm_inputs.push_back(std::move(obj));
			} else {
				norm_inputs.push_back(elem);
			}
		}
		*inputs_val = std::move(norm_inputs);
	}

	if (json::value* state_val = out.if_contains("state"); state_val && state_val->is_object()) {
		json::object& state_obj = state_val->as_object();
		if (json::value* blend_val = state_obj.if_contains("blend")) {
			if (blend_val->is_string() && blend_val->as_string() == "none") {
				*blend_val = json::array{};
			} else if (blend_val->is_object()) {
				json::array arr;
				arr.push_back(*blend_val);
				*blend_val = std::move(arr);
			} else if (blend_val->is_array()) {
				for (json::value& elem : blend_val->as_array()) {
					if (elem.is_string() && elem.as_string() == "none") {
						elem = json::object{};
					}
				}
			}
		}
	}

	if (json::value* targets_val = out.if_contains("targets"); targets_val && targets_val->is_object()) {
		json::object& targets_obj = targets_val->as_object();
		if (json::value* colors_val = targets_obj.if_contains("color"); colors_val && colors_val->is_array()) {
			for (json::value& elem : colors_val->as_array()) {
				if (!elem.is_object()) {
					continue;
				}
				json::object& cobj = elem.as_object();
				if (json::value* cv = cobj.if_contains("clear_value"); cv && is_finite_number(*cv)) {
					const double scalar = cv->to_number<double>();
					*cv = json::array{ scalar, scalar, scalar, scalar };
				}
			}
		}
	}

	return out;
}

std::optional<std::pair<std::string, std::string>> rnd::check_pass_fields(const desc::desc_system& desc_system,
	const json::object& data)
{
	const desc::type_schema* schema = desc_system.find_schema(pass_desc::__type);
	if (!schema) {
		return std::pair{ std::string{}, std::string{ "'pass_desc' has no registered schema" } };
	}
	json::object fields;
	for (const auto& kv : data) {
		if (!std::string_view{ kv.key() }.starts_with("__")) {
			fields.emplace(kv.key(), kv.value());
		}
	}
	const desc::override_failure failure = desc::check_override_object(*schema, fields, nullptr, &desc_system.schemas());
	if (failure.status == desc::override_status::stale) {
		return std::pair{ failure.pointer, std::format("'{}' is no field of pass_desc", failure.pointer) };
	}
	if (failure.status == desc::override_status::bad_value) {
		const std::string expected = desc::override_expectation(*schema, failure, &desc_system.schemas());
		return std::pair{ failure.pointer, expected.empty()
			? std::format("the value of '{}' does not fit", failure.pointer)
			: std::format("the value of '{}' does not fit: expected {}", failure.pointer, expected) };
	}
	if (const json::value* params = fields.if_contains("params"); params && !params->is_null()) {
		if (!params->is_object()) {
			return std::pair{ std::string{ "/params" }, std::string{ "'params' is an object of values by name" } };
		}
		for (const auto& member : params->get_object()) {
			if (member.key().empty()) {
				return std::pair{ std::string{ "/params" }, std::string{ "a param has a name" } };
			}
			// The type of the pass says what a param is; without a `primitive` here it is the parent's, see check_pass_params.
			const json::value* primitive = fields.if_contains("primitive");
			if (primitive && primitive->is_string() && !member.value().is_null()) {
				if (auto bad = param_problem(primitive->get_string(), member.key(), pass_param_value{ member.value() })) {
					return bad;
				}
			}
		}
	}
	return std::nullopt;
}

std::optional<std::pair<std::string, std::string>> rnd::check_pass_params(const pass_desc& pass)
{
	if (!pass.primitive) {
		return std::nullopt;
	}
	for (const auto& [name, value] : pass.params) {
		if (auto bad = param_problem(*pass.primitive, name, value)) {
			return bad;
		}
	}
	return std::nullopt;
}

std::string_view rnd::pass_param_value::setting() const
{
	const json::object* object = json.if_object();
	const json::value* name = object && object->size() == 1 ? object->if_contains("setting") : nullptr;
	return name && name->is_string() ? std::string_view{ name->get_string() } : std::string_view{};
}

std::optional<std::array<float, 4>> rnd::pass_param_value::numbers() const
{
	std::array<float, 4> out{};
	const auto read = [](const json::value& item, float& number) {
		if (!item.is_number()) return false;
		number = static_cast<float>(item.to_number<double>());
		return std::isfinite(number);
	};
	const json::array* items = json.if_array();
	if (!items) {
		return read(json, out[0]) ? std::optional{ out } : std::nullopt;
	}
	if (items->empty() || items->size() > out.size()) {
		return std::nullopt;
	}
	for (std::size_t i = 0; i < items->size(); ++i) {
		if (!read((*items)[i], out[i])) return std::nullopt;
	}
	return out;
}

void rnd::pass_desc::deserialize(desc::desc_system& desc_system, const json::object& data)
{
	const json::object normalized = normalize_pass_json(data);
	desc::schema_desc<pass_desc, desc::schema_kind::desc>::deserialize(desc_system, normalized);
}

std::optional<std::uint32_t> rnd::layer_mask_of(std::string_view layers)
{
	if (layers == "all") {
		return k_all_layers;
	}
	std::uint32_t mask = 0;
	const char* at = layers.data();
	const char* const end = at + layers.size();
	const auto skip_spaces = [&] { while (at != end && *at == ' ') ++at; };
	for (;;) {
		skip_spaces();
		std::uint32_t layer = 0;
		const auto [next, error] = std::from_chars(at, end, layer);
		if (error != std::errc{} || layer > 31) {
			return std::nullopt;
		}
		mask |= 1u << layer;
		at = next;
		skip_spaces();
		if (at == end) {
			return mask;
		}
		if (*at++ != ',') {
			return std::nullopt;
		}
	}
}
