#include <snk/render/rnd_pipeline_desc.h>
#include <snk/desc/desc_schema_ops.h>
#include <snk/desc/desc_system.h>
#include <snk/model_codec/res_reference.h>
#include <snk/resource/res_diagnostics.h>
#include <snk/resource/res_system.h>

#include <algorithm>
#include <format>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
	rnd::pipeline_problem make_problem(const res::tag& scope, std::string_view code, std::string json_pointer, std::string message)
	{
		rnd::pipeline_problem out;
		out.source = std::string{ rnd::pipeline_problem::source_name };
		out.scope = scope;
		out.code = std::string{ code };
		out.json_pointer = std::move(json_pointer);
		out.message = std::move(message);
		return out;
	}

	bool is_link_key(std::string_view key)
	{
		return key.starts_with("__") || key == "name" || key == "enabled" || key == "when";
	}

	// Silent: check_pipeline_json reports what does not fit the pass_when_desc schema.
	std::optional<rnd::pass_when_desc> parse_when_desc(const json::value& in)
	{
		if (!in.is_object()) {
			return std::nullopt;
		}
		rnd::pass_when_desc out;
		if (const json::value* view = in.as_object().if_contains("view"); view && view->is_object()) {
			rnd::pass_view_condition_desc condition;
			for (const rnd::view_condition_field& field : rnd::k_view_conditions) {
				if (const json::value* flag = view->as_object().if_contains(field.name); flag && flag->is_bool()) {
					condition.*field.value = flag->as_bool();
				}
			}
			out.view = condition;
		}
		if (const json::value* settings = in.as_object().if_contains("settings"); settings && settings->is_array()) {
			for (const json::value& item : settings->as_array()) {
				const json::object* entry = item.if_object();
				const json::value* key = entry ? entry->if_contains("key") : nullptr;
				const json::value* equals = entry ? entry->if_contains("equals") : nullptr;
				const json::value* setting = entry ? entry->if_contains("setting") : nullptr;
				if (key && key->is_string() && equals) {
					out.settings.push_back({ std::string{ std::string_view{ key->get_string() } }, rnd::setting_value{ *equals }, {}, false });
				} else if (setting && setting->is_string()) {
					out.settings.push_back({ {}, {}, std::string{ std::string_view{ setting->get_string() } }, true });
				}
			}
		}
		return out;
	}

	void check_schema_fields(const desc::desc_system& descs, const res::tag& scope, std::string_view schema_name,
		const json::object& fields, const std::string& prefix, std::vector<rnd::pipeline_problem>& problems)
	{
		const desc::type_schema* schema = descs.find_schema(schema_name);
		if (!schema) {
			return;
		}
		const desc::override_failure failure = desc::check_override_object(*schema, fields, nullptr, &descs.schemas());
		if (failure.status == desc::override_status::stale) {
			problems.push_back(make_problem(scope, "pipeline/unknown_field", prefix + failure.pointer,
				std::format("'{}' is no field of {}", failure.pointer, schema_name)));
		} else if (failure.status == desc::override_status::bad_value) {
			const std::string expected = desc::override_expectation(*schema, failure, &descs.schemas());
			problems.push_back(make_problem(scope, "pipeline/invalid_value", prefix + failure.pointer, expected.empty()
				? std::format("the value of '{}' does not fit", failure.pointer)
				: std::format("the value of '{}' does not fit: expected {}", failure.pointer, expected)));
		}
	}

	json::object link_to_json(const rnd::pipeline_pass_link& link)
	{
		json::object obj;
		obj["__type"] = "pass_desc";
		obj["__version"] = rnd::k_pass_desc_version;
		obj["name"] = link.name;
		if (link.has_parent_key) {
			obj["__parent"] = link.parent.is_valid() ? std::string_view{ link.parent.view() } : std::string_view{ link.raw_parent };
		}
		if (!link.enabled) {
			obj["enabled"] = false;
		}
		if (link.when) {
			json::object when_obj;
			if (link.when->view) {
				json::object view_obj;
				for (const rnd::view_condition_field& field : rnd::k_view_conditions) {
					if (const std::optional<bool>& wanted = *link.when->view.*field.value) {
						view_obj[field.name] = *wanted;
					}
				}
				if (!view_obj.empty()) {
					when_obj["view"] = std::move(view_obj);
				}
			}
			if (!link.when->settings.empty()) {
				json::array settings;
				for (const rnd::pass_setting_condition_desc& condition : link.when->settings) {
					settings.push_back(condition.setting.empty() ? json::object{ { "key", condition.key }, { "equals", condition.equals.value } }
						: json::object{ { "setting", condition.setting }, { "nonzero", true } });
				}
				when_obj["settings"] = std::move(settings);
			}
			if (!when_obj.empty()) {
				obj["when"] = std::move(when_obj);
			}
		}
		for (const auto& kv : link.overrides) {
			obj.emplace(kv.key(), kv.value());
		}
		return obj;
	}

	// parse_when_desc drops a condition it cannot read, which would leave the pass always on.
	void check_setting_conditions(const res::tag& scope, const json::object& when, const std::string& pointer,
		std::vector<rnd::pipeline_problem>& problems)
	{
		const json::value* settings = when.if_contains("settings");
		if (!settings || settings->is_null()) {
			return;
		}
		const auto refuse = [&](std::string at) {
			problems.push_back(make_problem(scope, "pipeline/invalid_when", std::move(at),
				"'settings' is a list of {\"key\": name, \"equals\": boolean, number or string} and {\"setting\": name, \"nonzero\": true}"));
		};
		if (!settings->is_array()) {
			refuse(pointer);
			return;
		}
		for (std::size_t i = 0; i < settings->get_array().size(); ++i) {
			const json::object* entry = settings->get_array()[i].if_object();
			const json::value* key = entry ? entry->if_contains("key") : nullptr;
			const json::value* equals = entry ? entry->if_contains("equals") : nullptr;
			const json::value* setting = entry ? entry->if_contains("setting") : nullptr;
			const json::value* nonzero = entry ? entry->if_contains("nonzero") : nullptr;
			const auto is_name = [](const json::value* name) { return name && name->is_string() && !name->get_string().empty(); };
			const bool compares = is_name(key) && equals && (equals->is_bool() || equals->is_number() || equals->is_string()) && !setting && !nonzero;
			const bool asks_nonzero = is_name(setting) && nonzero && nonzero->is_bool() && nonzero->get_bool() && !key && !equals;
			if (!compares && !asks_nonzero) {
				refuse(std::format("{}/{}", pointer, i));
			}
		}
	}

	void check_link(const desc::desc_system& descs, const res::tag& scope, const json::object& link, const std::string& link_ptr,
		std::vector<rnd::pipeline_problem>& problems)
	{
		json::object fields;
		for (const auto& kv : link) {
			if (!is_link_key(std::string_view{ kv.key() })) {
				fields.emplace(kv.key(), kv.value());
			}
		}
		if (const auto bad = rnd::check_pass_fields(descs, rnd::normalize_pass_json(fields))) {
			problems.push_back(make_problem(scope, "pipeline/invalid_pass", link_ptr + bad->first, bad->second));
		}
		if (const json::value* when = link.if_contains("when"); when && !when->is_null()) {
			if (!when->is_object()) {
				problems.push_back(make_problem(scope, "pipeline/invalid_when", link_ptr + "/when", "'when' must be an object"));
			} else {
				check_schema_fields(descs, scope, "pass_when_desc", when->as_object(), link_ptr + "/when", problems);
				check_setting_conditions(scope, when->as_object(), link_ptr + "/when/settings", problems);
			}
		}
	}

}

json::value rnd::pipeline_passes_to_json(const std::vector<pipeline_pass_link>& passes)
{
	json::array out;
	out.reserve(passes.size());
	for (const pipeline_pass_link& link : passes) {
		if (link.repeat) {
			json::object repeat{ { "count", static_cast<std::int64_t>(link.repeat->count) } };
			if (!link.repeat->swap.empty()) {
				json::array swap;
				for (const std::string& name : link.repeat->swap) {
					swap.emplace_back(name);
				}
				repeat["swap"] = std::move(swap);
			}
			out.push_back(json::object{ { "repeat", std::move(repeat) }, { "passes", pipeline_passes_to_json(link.group) } });
			continue;
		}
		out.push_back(link_to_json(link));
	}
	return json::value(std::move(out));
}

bool rnd::pipeline_passes_from_json(std::vector<pipeline_pass_link>& passes, const json::value& in,
	std::string_view pointer, std::vector<pipeline_problem>* problems)
{
	const std::string base = pointer.empty() ? std::string{ "/passes" } : std::string{ pointer };
	if (!in.is_array()) {
		if (problems) {
			problems->push_back(make_problem({}, "pipeline/invalid_passes", base, "'passes' must be an array"));
		}
		return false;
	}

	std::vector<pipeline_pass_link> parsed;
	parsed.reserve(in.as_array().size());

	for (std::size_t i = 0; i < in.as_array().size(); ++i) {
		const json::value& item = in.as_array()[i];
		const std::string elem_ptr = std::format("{}/{}", base, i);
		if (!item.is_object()) {
			if (!problems) {
				return false;
			}
			problems->push_back(make_problem({}, "pipeline/invalid_link", elem_ptr, "pass link must be a JSON object"));
			// Keeps the later links at their own /passes/N.
			parsed.emplace_back();
			continue;
		}

		const json::object& obj = item.as_object();
		if (obj.contains("repeat")) {
			pipeline_pass_link group;
			pass_repeat_desc repeat;
			const json::object* spec = obj.at("repeat").if_object();
			const json::value* count = spec ? spec->if_contains("count") : nullptr;
			const json::value* swap = spec ? spec->if_contains("swap") : nullptr;
			if (count && count->is_int64() && count->get_int64() >= 0 && count->get_int64() <= std::numeric_limits<std::uint32_t>::max()) {
				repeat.count = static_cast<std::uint32_t>(count->get_int64());
			}
			if (swap && swap->is_array()) {
				for (const json::value& name : swap->get_array()) {
					repeat.swap.emplace_back(name.is_string() ? std::string_view{ name.get_string() } : std::string_view{});
				}
			}
			const json::value* inner = obj.if_contains("passes");
			const std::size_t extra = obj.size() - 1 - (inner ? 1u : 0u);
			const bool empty_swap = swap && (!swap->is_array() || swap->get_array().empty());
			if (problems && (extra != 0 || !spec || !count || spec->size() != (swap ? 2u : 1u) || empty_swap || !inner
				|| !inner->is_array())) {
				problems->push_back(make_problem({}, "pipeline/invalid_repeat", elem_ptr,
					"a repeat group is {\"repeat\": {\"count\": n, \"swap\": [\"a\", \"b\"] (optional)}, \"passes\": [...]}"));
			}
			if (inner && inner->is_array()) {
				for (std::size_t j = 0; j < inner->get_array().size(); ++j) {
					const json::value& element = inner->get_array()[j];
					if (element.is_object() && element.get_object().contains("repeat") && problems) {
						problems->push_back(make_problem({}, "pipeline/nested_repeat", std::format("{}/passes/{}", elem_ptr, j),
							"a repeat group cannot hold another one"));
					}
				}
				if (!pipeline_passes_from_json(group.group, *inner, elem_ptr + "/passes", problems)) {
					return false;
				}
			}
			group.repeat = std::move(repeat);
			parsed.push_back(std::move(group));
			continue;
		}
		if (const json::value* type_val = obj.if_contains("__type")) {
			if (!type_val->is_string() || type_val->as_string() != "pass_desc") {
				if (problems) {
					problems->push_back(make_problem({}, "pipeline/invalid_pass_type", elem_ptr + "/__type",
						"pass link '__type' must be 'pass_desc'"));
				}
			}
		}

		pipeline_pass_link link;
		if (const json::value* name_val = obj.if_contains("name")) {
			if (name_val->is_string()) {
				link.name = std::string{ name_val->as_string().data(), name_val->as_string().size() };
			} else if (problems) {
				problems->push_back(make_problem({}, "pipeline/empty_pass_name", elem_ptr + "/name",
					"pass 'name' must be a string"));
			}
		}

		if (const json::value* parent_val = obj.if_contains("__parent")) {
			link.has_parent_key = true;
			if (parent_val->is_string()) {
				link.raw_parent = std::string{ parent_val->as_string().data(), parent_val->as_string().size() };
				if (!link.raw_parent.empty()) {
					link.parent = res::tag{ link.raw_parent };
				}
			} else if (const auto ref = res::reference_from_json(*parent_val); ref && ref->path.is_valid()) {
				link.parent = ref->path;
				link.raw_parent = link.parent.string();
			} else if (problems) {
				problems->push_back(make_problem({}, "pipeline/missing_parent", elem_ptr + "/__parent",
					"pass '__parent' must be a tag string"));
			}
		}

		if (const json::value* enabled_val = obj.if_contains("enabled")) {
			if (enabled_val->is_bool()) {
				link.enabled = enabled_val->as_bool();
			} else if (problems) {
				problems->push_back(make_problem({}, "pipeline/invalid_pass", elem_ptr + "/enabled",
					"pass 'enabled' must be a boolean"));
			}
		}

		if (const json::value* when_val = obj.if_contains("when")) {
			link.when = parse_when_desc(*when_val);
		}

		for (const auto& kv : obj) {
			const std::string_view key{ kv.key().data(), kv.key().size() };
			if (is_link_key(key)) {
				continue;
			}
			link.overrides.emplace(kv.key(), kv.value());
		}

		parsed.push_back(std::move(link));
	}

	passes = std::move(parsed);
	return true;
}

std::vector<rnd::pipeline_problem> rnd::check_pipeline_json(const desc::desc_system& desc_system, const res::tag& scope,
	const json::object& data)
{
	std::vector<pipeline_problem> problems;
	if (data.contains("__parent")) {
		problems.push_back(make_problem(scope, "pipeline/root_parent", "/__parent",
			"a pipeline_desc has no '__parent': each pass link names the pass it derives from"));
	}

	json::object root_fields;
	for (const auto& kv : data) {
		const std::string_view key{ kv.key() };
		if (!key.starts_with("__") && key != "passes") {
			root_fields.emplace(kv.key(), kv.value());
		}
	}
	check_schema_fields(desc_system, scope, pipeline_desc::__type, root_fields, {}, problems);

	// The schema gives "format" a default; a file must still say which one.
	if (const json::value* targets = data.if_contains("targets"); targets && targets->is_object()) {
		for (const auto& kv : targets->as_object()) {
			if (kv.value().is_object() && !kv.value().as_object().contains("format")) {
				const std::string_view name{ kv.key() };
				problems.push_back(make_problem(scope, "pipeline/target_format",
					"/targets/" + res::json_pointer_token(name) + "/format",
					std::format("pipeline target '{}' must declare 'format'", name)));
			}
		}
	}

	// The schema gives the numbers of a setting values too.
	if (const json::value* settings = data.if_contains("settings"); settings && settings->is_object()) {
		for (const auto& kv : settings->as_object()) {
			const json::object* setting = kv.value().if_object();
			for (const std::string_view field : { "default", "min", "max" }) {
				const json::value* number = setting ? setting->if_contains(field) : nullptr;
				if (!setting || (number && !number->is_null())) continue;
				const std::string_view name{ kv.key() };
				problems.push_back(make_problem(scope, "pipeline/invalid_setting", std::format("/settings/{}/{}", res::json_pointer_token(name), field),
					std::format("setting '{}' must declare '{}'", name, field)));
			}
		}
	}

	const json::value* passes = data.if_contains("passes");
	if (!passes) {
		problems.push_back(make_problem(scope, "pipeline/invalid_passes", "/passes", "pipeline_desc must declare 'passes'"));
		return problems;
	}
	std::vector<pipeline_pass_link> links;
	pipeline_passes_from_json(links, *passes, "/passes", &problems);
	if (passes->is_array()) {
		const json::array& items = passes->as_array();
		for (std::size_t i = 0; i < items.size(); ++i) {
			if (!items[i].is_object()) {
				continue;
			}
			const json::object& link = items[i].as_object();
			const std::string link_ptr = std::format("/passes/{}", i);
			if (!link.contains("repeat")) {
				check_link(desc_system, scope, link, link_ptr, problems);
				continue;
			}
			const json::value* inner = link.if_contains("passes");
			if (!inner || !inner->is_array()) continue;
			for (std::size_t j = 0; j < inner->get_array().size(); ++j) {
				const json::object* element = inner->get_array()[j].if_object();
				if (element && !element->contains("repeat")) {
					check_link(desc_system, scope, *element, std::format("{}/passes/{}", link_ptr, j), problems);
				}
			}
		}
	}

	for (pipeline_problem& p : problems) {
		if (!p.scope.is_valid()) {
			p.scope = scope;
		}
	}
	return problems;
}

std::vector<rnd::pipeline_problem> rnd::pipeline_problems_of(const res::res_handle<pipeline_desc>& handle)
{
	if (handle.is_ready() && !handle.has_error()) {
		return {};
	}
	const res::tag scope = res::refused_tag(handle);

	res::diagnostics_collector collector;
	handle.collect_into(collector);
	const std::vector<res::diagnostic> items = collector.items();

	const bool has_cycle = std::ranges::any_of(items, [](const res::diagnostic& d) {
		return d.kind == res::diagnostic_kind::cycle || d.kind == "pipeline/cycle";
	});

	std::vector<pipeline_problem> out;
	for (const res::diagnostic& d : items) {
		if (d.severity != res::diagnostic_severity::error) {
			continue;
		}
		// Keep diagnostics recorded on the pipeline's own file (carrying `/passes/N/...` pointers).
		if (scope.is_valid() && !d.resource.empty() && d.resource != scope.view()) {
			continue;
		}
		std::string code = d.kind;
		if (code == res::diagnostic_kind::missing_parent) {
			code = has_cycle ? "pipeline/cycle" : "pipeline/missing_parent";
		} else if (code == res::diagnostic_kind::cycle) {
			code = "pipeline/cycle";
		} else if (code == res::diagnostic_kind::reference) {
			code = "pipeline/invalid_reference";
		} else if (!code.starts_with("pipeline/")) {
			code = "pipeline/" + code;
		}
		out.push_back(make_problem(scope, code, d.json_path, d.reason));
	}

	if (out.empty() && handle.has_error()) {
		out.push_back(make_problem(scope, has_cycle ? "pipeline/cycle" : "pipeline/load", {}, handle.error_text()));
	}
	return out;
}
