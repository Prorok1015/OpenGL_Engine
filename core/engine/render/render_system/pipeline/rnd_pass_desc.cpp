#include <snk/render/rnd_pass_desc.h>
#include <snk/desc/desc_describe.h>
#include <snk/desc/desc_schema_ops.h>
#include <snk/resource/res_diagnostics.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
	bool is_header_or_link_key(std::string_view key, bool allow_link_keys)
	{
		if (key == "__type" || key == "__version" || key == "__guid" || key == "__parent") {
			return true;
		}
		if (allow_link_keys && (key == "name" || key == "enabled" || key == "when")) {
			return true;
		}
		return false;
	}

	bool is_known_key(std::span<const std::string_view> keys, std::string_view key)
	{
		return std::ranges::find(keys, key) != keys.end();
	}

	template<typename E>
	bool is_valid_enum_string(const json::value& v)
	{
		if (!v.is_string()) {
			return false;
		}
		const desc::enum_schema schema = desc::make_enum_schema<E>();
		const std::string_view text{ v.as_string().data(), v.as_string().size() };
		return std::ranges::any_of(schema.items, [&](const desc::enum_item& item) { return item.name == text; });
	}

	bool is_finite_number(const json::value& v)
	{
		return v.is_number() && std::isfinite(v.to_number<double>());
	}

	bool is_vec4_or_scalar(const json::value& v)
	{
		if (is_finite_number(v)) {
			return true;
		}
		if (!v.is_array() || v.as_array().size() != 4) {
			return false;
		}
		return std::ranges::all_of(v.as_array(), is_finite_number);
	}

	std::optional<std::pair<std::string, std::string>> check_blend_element(const json::value& item, std::string_view path)
	{
		if (item.is_string()) {
			const std::string_view s{ item.as_string().data(), item.as_string().size() };
			if (s == "none") {
				return std::nullopt;
			}
			return std::pair{ std::string{ path }, std::format("unknown blend shorthand '{}' (expected 'none' or object)", s) };
		}
		if (!item.is_object()) {
			return std::pair{ std::string{ path }, "blend entry must be an object or 'none'" };
		}
		constexpr std::array<std::string_view, 3> k_keys{ "src", "dst", "eq" };
		for (const auto& kv : item.as_object()) {
			const std::string_view k{ kv.key().data(), kv.key().size() };
			const std::string sub = std::string{ path } + "/" + res::json_pointer_token(k);
			if (!is_known_key(k_keys, k)) {
				return std::pair{ sub, std::format("unknown blend field '{}'", k) };
			}
			if (kv.value().is_null()) {
				continue;
			}
			if ((k == "src" || k == "dst") && !is_valid_enum_string<rnd::pass_blend_factor>(kv.value())) {
				return std::pair{ sub, std::format("invalid blend factor at '{}'", k) };
			}
			if (k == "eq" && !is_valid_enum_string<rnd::pass_blend_eq>(kv.value())) {
				return std::pair{ sub, "invalid blend equation" };
			}
		}
		return std::nullopt;
	}

	// Expands shorthand forms ("inputs": ["accum"], "blend": "none" / {...}, scalar clear_value) into schema form.
	json::object normalize_pass_json(const json::object& data)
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
}

std::optional<std::pair<std::string, std::string>> rnd::check_pass_json_fields(const json::object& data, bool allow_link_keys)
{
	constexpr std::array<std::string_view, 7> k_top_keys{
		"primitive", "filter", "shader", "inputs", "state", "targets", "when_empty"
	};

	for (const auto& kv : data) {
		const std::string_view key{ kv.key().data(), kv.key().size() };
		if (is_header_or_link_key(key, allow_link_keys)) {
			continue;
		}
		const std::string path = "/" + res::json_pointer_token(key);
		if (!is_known_key(k_top_keys, key)) {
			return std::pair{ path, std::format("unknown pass_desc field '{}'", key) };
		}
		const json::value& val = kv.value();
		if (val.is_null()) {
			continue;
		}

		if (key == "primitive") {
			if (!val.is_string()) {
				return std::pair{ path, "'primitive' must be a string" };
			}
		} else if (key == "when_empty") {
			if (!is_valid_enum_string<pass_when_empty>(val)) {
				return std::pair{ path, "invalid 'when_empty' (expected 'run' or 'skip')" };
			}
		} else if (key == "filter") {
			if (!val.is_object()) {
				return std::pair{ path, "'filter' must be an object" };
			}
			constexpr std::array<std::string_view, 3> k_filter_keys{ "queue", "layers", "sort" };
			for (const auto& fkv : val.as_object()) {
				const std::string_view fk{ fkv.key().data(), fkv.key().size() };
				const std::string fpath = path + "/" + res::json_pointer_token(fk);
				if (!is_known_key(k_filter_keys, fk)) {
					return std::pair{ fpath, std::format("unknown filter field '{}'", fk) };
				}
				if (fkv.value().is_null()) {
					continue;
				}
				if (fk == "queue" && !is_valid_enum_string<pass_filter_queue>(fkv.value())) {
					return std::pair{ fpath, "invalid filter 'queue'" };
				}
				if (fk == "layers" && (!fkv.value().is_string() || fkv.value().as_string() != "all")) {
					return std::pair{ fpath, "invalid filter 'layers' (expected 'all' in Step 1)" };
				}
				if (fk == "sort" && !is_valid_enum_string<pass_sort_mode>(fkv.value())) {
					return std::pair{ fpath, "invalid filter 'sort'" };
				}
			}
		} else if (key == "shader") {
			if (!val.is_object()) {
				return std::pair{ path, "'shader' must be an object" };
			}
			constexpr std::array<std::string_view, 4> k_shader_keys{ "source", "shader_pass", "vertex", "fragment" };
			for (const auto& skv : val.as_object()) {
				const std::string_view sk{ skv.key().data(), skv.key().size() };
				const std::string spath = path + "/" + res::json_pointer_token(sk);
				if (!is_known_key(k_shader_keys, sk)) {
					return std::pair{ spath, std::format("unknown shader field '{}'", sk) };
				}
				if (skv.value().is_null()) {
					continue;
				}
				if (sk == "source" && !is_valid_enum_string<pass_shader_source>(skv.value())) {
					return std::pair{ spath, "invalid shader 'source'" };
				}
				if (sk == "shader_pass" && !skv.value().is_string()) {
					return std::pair{ spath, "'shader_pass' must be a string" };
				}
				if ((sk == "vertex" || sk == "fragment") && !skv.value().is_string() && !skv.value().is_object()) {
					return std::pair{ spath, std::format("'{}' must be a tag or reference", sk) };
				}
			}
		} else if (key == "inputs") {
			if (!val.is_array()) {
				return std::pair{ path, "'inputs' must be an array" };
			}
			std::size_t idx = 0;
			for (const json::value& item : val.as_array()) {
				const std::string ipath = std::format("{}/{}", path, idx++);
				if (item.is_string()) {
					continue;
				}
				if (!item.is_object()) {
					return std::pair{ ipath, "input entry must be an object or target name string" };
				}
				constexpr std::array<std::string_view, 3> k_input_keys{ "name", "target", "slot" };
				for (const auto& ikv : item.as_object()) {
					const std::string_view ik{ ikv.key().data(), ikv.key().size() };
					const std::string sub = ipath + "/" + res::json_pointer_token(ik);
					if (!is_known_key(k_input_keys, ik)) {
						return std::pair{ sub, std::format("unknown input field '{}'", ik) };
					}
					if ((ik == "name" || ik == "target") && !ikv.value().is_string()) {
						return std::pair{ sub, "input target name must be a string" };
					}
					if (ik == "slot" && !ikv.value().is_null() && !ikv.value().is_int64() && !ikv.value().is_uint64()) {
						return std::pair{ sub, "input 'slot' must be a non-negative integer" };
					}
				}
			}
		} else if (key == "state") {
			if (!val.is_object()) {
				return std::pair{ path, "'state' must be an object" };
			}
			constexpr std::array<std::string_view, 4> k_state_keys{ "blend", "depth", "cull", "polygon" };
			for (const auto& stkv : val.as_object()) {
				const std::string_view stk{ stkv.key().data(), stkv.key().size() };
				const std::string stpath = path + "/" + res::json_pointer_token(stk);
				if (!is_known_key(k_state_keys, stk)) {
					return std::pair{ stpath, std::format("unknown state field '{}'", stk) };
				}
				const json::value& sv = stkv.value();
				if (sv.is_null()) {
					continue;
				}
				if (stk == "cull" && !is_valid_enum_string<pass_cull_mode>(sv)) {
					return std::pair{ stpath, "invalid 'cull' mode" };
				}
				if (stk == "polygon" && !is_valid_enum_string<pass_polygon_mode>(sv)) {
					return std::pair{ stpath, "invalid 'polygon' mode" };
				}
				if (stk == "depth") {
					if (!sv.is_object()) {
						return std::pair{ stpath, "'depth' state must be an object" };
					}
					constexpr std::array<std::string_view, 3> k_depth_keys{ "test", "write", "func" };
					for (const auto& dkv : sv.as_object()) {
						const std::string_view dk{ dkv.key().data(), dkv.key().size() };
						const std::string dpath = stpath + "/" + res::json_pointer_token(dk);
						if (!is_known_key(k_depth_keys, dk)) {
							return std::pair{ dpath, std::format("unknown depth state field '{}'", dk) };
						}
						if (dkv.value().is_null()) {
							continue;
						}
						if ((dk == "test" || dk == "write") && !dkv.value().is_bool()) {
							return std::pair{ dpath, std::format("depth '{}' must be a boolean", dk) };
						}
						if (dk == "func" && !is_valid_enum_string<pass_depth_func>(dkv.value())) {
							return std::pair{ dpath, "invalid depth 'func'" };
						}
					}
				}
				if (stk == "blend") {
					if (sv.is_string() || sv.is_object()) {
						if (auto err = check_blend_element(sv, stpath)) {
							return err;
						}
					} else if (sv.is_array()) {
						std::size_t bidx = 0;
						for (const json::value& item : sv.as_array()) {
							if (auto err = check_blend_element(item, std::format("{}/{}", stpath, bidx++))) {
								return err;
							}
						}
					} else {
						return std::pair{ stpath, "'blend' must be an array, an object or 'none'" };
					}
				}
			}
		} else if (key == "targets") {
			if (!val.is_object()) {
				return std::pair{ path, "'targets' must be an object" };
			}
			constexpr std::array<std::string_view, 2> k_targets_keys{ "color", "depth" };
			for (const auto& tkv : val.as_object()) {
				const std::string_view tk{ tkv.key().data(), tkv.key().size() };
				const std::string tpath = path + "/" + res::json_pointer_token(tk);
				if (!is_known_key(k_targets_keys, tk)) {
					return std::pair{ tpath, std::format("unknown targets field '{}'", tk) };
				}
				const json::value& tv = tkv.value();
				if (tv.is_null()) {
					continue;
				}
				if (tk == "color") {
					if (!tv.is_array()) {
						return std::pair{ tpath, "'targets.color' must be an array" };
					}
					constexpr std::array<std::string_view, 3> k_color_keys{ "name", "load", "clear_value" };
					std::size_t cidx = 0;
					for (const json::value& item : tv.as_array()) {
						const std::string cpath = std::format("{}/{}", tpath, cidx++);
						if (!item.is_object()) {
							return std::pair{ cpath, "color target entry must be an object" };
						}
						for (const auto& ckv : item.as_object()) {
							const std::string_view ck{ ckv.key().data(), ckv.key().size() };
							const std::string sub = cpath + "/" + res::json_pointer_token(ck);
							if (!is_known_key(k_color_keys, ck)) {
								return std::pair{ sub, std::format("unknown color target field '{}'", ck) };
							}
							if (ck == "name" && !ckv.value().is_string()) {
								return std::pair{ sub, "color target 'name' must be a string" };
							}
							if (ck == "load" && !is_valid_enum_string<pass_load_op>(ckv.value())) {
								return std::pair{ sub, "invalid color target 'load'" };
							}
							if (ck == "clear_value" && !ckv.value().is_null() && !is_vec4_or_scalar(ckv.value())) {
								return std::pair{ sub, "color 'clear_value' must be [r, g, b, a] or a number" };
							}
						}
					}
				} else if (tk == "depth") {
					if (!tv.is_object()) {
						return std::pair{ tpath, "'targets.depth' must be an object" };
					}
					constexpr std::array<std::string_view, 3> k_dtarget_keys{ "name", "load", "clear_value" };
					for (const auto& dkv : tv.as_object()) {
						const std::string_view dk{ dkv.key().data(), dkv.key().size() };
						const std::string sub = tpath + "/" + res::json_pointer_token(dk);
						if (!is_known_key(k_dtarget_keys, dk)) {
							return std::pair{ sub, std::format("unknown depth target field '{}'", dk) };
						}
						if (dkv.value().is_null()) {
							continue;
						}
						if (dk == "name" && !dkv.value().is_string()) {
							return std::pair{ sub, "depth target 'name' must be a string" };
						}
						if (dk == "load" && !is_valid_enum_string<pass_load_op>(dkv.value())) {
							return std::pair{ sub, "invalid depth target 'load'" };
						}
						if (dk == "clear_value" && !is_finite_number(dkv.value())) {
							return std::pair{ sub, "depth 'clear_value' must be a finite number" };
						}
					}
				}
			}
		}
	}

	return std::nullopt;
}

void rnd::pass_desc::deserialize(desc::desc_system& desc_system, const json::object& data)
{
	const json::object normalized = normalize_pass_json(data);
	desc::schema_desc<pass_desc, desc::schema_kind::desc>::deserialize(desc_system, normalized);
}
