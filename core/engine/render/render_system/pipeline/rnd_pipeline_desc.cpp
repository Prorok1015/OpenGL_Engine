#include <snk/render/rnd_pipeline_desc.h>
#include <snk/desc/desc_describe.h>
#include <snk/desc/desc_schema_ops.h>
#include <snk/driver/rnd_render_pass.h>
#include <snk/model_codec/res_reference.h>
#include <snk/resource/res_diagnostics.h>

#include <algorithm>
#include <array>
#include <format>
#include <map>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
	constexpr std::uint32_t k_combo_screen_view = 1u << 0;  // target_is_texture == false
	constexpr std::uint32_t k_combo_texture_view = 1u << 1; // target_is_texture == true
	constexpr std::uint32_t k_all_view_combos = k_combo_screen_view | k_combo_texture_view;

	std::uint32_t active_view_combos(const std::optional<rnd::pass_when_desc>& when) noexcept
	{
		if (!when || !when->view || !when->view->target_is_texture.has_value()) {
			return k_all_view_combos;
		}
		return *when->view->target_is_texture ? k_combo_texture_view : k_combo_screen_view;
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

	void check_pipeline_targets_json(const res::tag& scope, const json::object& data, std::vector<rnd::pipeline_problem>& problems)
	{
		const json::value* targets_val = data.if_contains("targets");
		if (!targets_val) {
			return;
		}
		if (!targets_val->is_object()) {
			problems.push_back(make_problem(scope, "pipeline/invalid_targets", "/targets", "'targets' must be an object"));
			return;
		}
		constexpr std::array<std::string_view, 4> k_target_keys{ "format", "size", "camera", "sampler" };
		constexpr std::array<std::string_view, 2> k_sampler_keys{ "filter", "wrap" };

		for (const auto& tkv : targets_val->as_object()) {
			const std::string_view tname{ tkv.key().data(), tkv.key().size() };
			const std::string base = "/targets/" + res::json_pointer_token(tname);
			if (!tkv.value().is_object()) {
				problems.push_back(make_problem(scope, "pipeline/invalid_target", base,
					std::format("pipeline target '{}' must be an object", tname)));
				continue;
			}
			const json::object& tobj = tkv.value().as_object();
			if (!tobj.contains("format")) {
				problems.push_back(make_problem(scope, "pipeline/target_format", base + "/format",
					std::format("pipeline target '{}' must declare 'format'", tname)));
			}
			for (const auto& fkv : tobj) {
				const std::string_view fk{ fkv.key().data(), fkv.key().size() };
				const std::string fpath = base + "/" + res::json_pointer_token(fk);
				if (std::ranges::find(k_target_keys, fk) == k_target_keys.end()) {
					problems.push_back(make_problem(scope, "pipeline/unknown_field", fpath,
						std::format("unknown field '{}' on pipeline target '{}'", fk, tname)));
					continue;
				}
				const json::value& fv = fkv.value();
				if (fk == "format" && !is_valid_enum_string<rnd::pipeline_target_format>(fv)) {
					problems.push_back(make_problem(scope, "pipeline/target_format", fpath,
						std::format("unknown target format at '{}'", fpath)));
				} else if (fk == "size" && !is_valid_enum_string<rnd::pipeline_target_size_mode>(fv)) {
					problems.push_back(make_problem(scope, "pipeline/invalid_target_size", fpath,
						std::format("invalid target size at '{}' (expected 'view')", fpath)));
				} else if (fk == "camera" && !fv.is_null() && !is_valid_enum_string<rnd::pipeline_camera_target_slot>(fv)) {
					problems.push_back(make_problem(scope, "pipeline/invalid_camera_slot", fpath,
						std::format("invalid camera target slot at '{}'", fpath)));
				} else if (fk == "sampler" && !fv.is_null()) {
					if (!fv.is_object()) {
						problems.push_back(make_problem(scope, "pipeline/invalid_sampler", fpath, "'sampler' must be an object"));
						continue;
					}
					for (const auto& skv : fv.as_object()) {
						const std::string_view sk{ skv.key().data(), skv.key().size() };
						const std::string spath = fpath + "/" + res::json_pointer_token(sk);
						if (std::ranges::find(k_sampler_keys, sk) == k_sampler_keys.end()) {
							problems.push_back(make_problem(scope, "pipeline/unknown_field", spath,
								std::format("unknown sampler field '{}'", sk)));
							continue;
						}
						if (sk == "filter" && !is_valid_enum_string<rnd::pipeline_sampler_filter>(skv.value())) {
							problems.push_back(make_problem(scope, "pipeline/invalid_sampler", spath, "invalid sampler 'filter'"));
						}
						if (sk == "wrap" && !is_valid_enum_string<rnd::pipeline_sampler_wrap>(skv.value())) {
							problems.push_back(make_problem(scope, "pipeline/invalid_sampler", spath, "invalid sampler 'wrap'"));
						}
					}
				}
			}
		}
	}

	bool parse_when_desc(const json::value& in, const std::string& when_ptr, std::optional<rnd::pass_when_desc>& out,
		std::vector<rnd::pipeline_problem>* problems)
	{
		if (in.is_null()) {
			out.reset();
			return true;
		}
		if (!in.is_object()) {
			if (problems) {
				problems->push_back(make_problem({}, "pipeline/invalid_when", when_ptr, "'when' must be an object"));
			}
			return false;
		}
		rnd::pass_when_desc parsed;
		for (const auto& kv : in.as_object()) {
			const std::string_view key{ kv.key().data(), kv.key().size() };
			const std::string kptr = when_ptr + "/" + res::json_pointer_token(key);
			if (key != "view") {
				if (problems) {
					problems->push_back(make_problem({}, "pipeline/unknown_when_kind", kptr,
						std::format("unknown 'when' condition '{}' (Step 1 supports 'view')", key)));
				}
				continue;
			}
			if (kv.value().is_null()) {
				continue;
			}
			if (!kv.value().is_object()) {
				if (problems) {
					problems->push_back(make_problem({}, "pipeline/invalid_when", kptr, "'when.view' must be an object"));
				}
				continue;
			}
			rnd::pass_view_condition_desc view_cond;
			for (const auto& vkv : kv.value().as_object()) {
				const std::string_view vkey{ vkv.key().data(), vkv.key().size() };
				const std::string vptr = kptr + "/" + res::json_pointer_token(vkey);
				if (vkey != "target_is_texture") {
					if (problems) {
						problems->push_back(make_problem({}, "pipeline/unknown_view_flag", vptr,
							std::format("unknown view condition flag '{}'", vkey)));
					}
					continue;
				}
				if (vkv.value().is_null()) {
					continue;
				}
				if (!vkv.value().is_bool()) {
					if (problems) {
						problems->push_back(make_problem({}, "pipeline/invalid_when", vptr,
							"'target_is_texture' must be a boolean"));
					}
					continue;
				}
				view_cond.target_is_texture = vkv.value().as_bool();
			}
			parsed.view = view_cond;
		}
		out = std::move(parsed);
		return true;
	}
}

json::value rnd::pipeline_passes_to_json(const std::vector<pipeline_pass_link>& passes)
{
	json::array out;
	out.reserve(passes.size());
	for (const pipeline_pass_link& link : passes) {
		json::object obj;
		obj["__type"] = "pass_desc";
		obj["__version"] = 1;
		obj["name"] = link.name;
		if (link.has_parent_key) {
			obj["__parent"] = link.parent.is_valid() ? std::string_view{ link.parent.view() } : std::string_view{ link.raw_parent };
		}
		if (!link.enabled) {
			obj["enabled"] = false;
		}
		if (link.when && link.when->view && link.when->view->target_is_texture.has_value()) {
			json::object view_obj;
			view_obj["target_is_texture"] = *link.when->view->target_is_texture;
			json::object when_obj;
			when_obj["view"] = std::move(view_obj);
			obj["when"] = std::move(when_obj);
		}
		for (const auto& kv : link.overrides) {
			obj.emplace(kv.key(), kv.value());
		}
		out.push_back(std::move(obj));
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
			if (problems) {
				problems->push_back(make_problem({}, "pipeline/invalid_pass", elem_ptr, "pass link must be a JSON object"));
			}
			parsed.emplace_back();
			continue;
		}

		const json::object& obj = item.as_object();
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
			parse_when_desc(*when_val, elem_ptr + "/when", link.when, problems);
		}

		for (const auto& kv : obj) {
			const std::string_view key{ kv.key().data(), kv.key().size() };
			if (key == "__type" || key == "__version" || key == "__guid"
				|| key == "name" || key == "__parent" || key == "enabled" || key == "when") {
				continue;
			}
			link.overrides.emplace(kv.key(), kv.value());
		}

		parsed.push_back(std::move(link));
	}

	passes = std::move(parsed);
	return true;
}

void rnd::pipeline_desc::deserialize(desc::desc_system& desc_system, const json::object& data)
{
	resolved_passes.clear();
	parse_problems.clear();

	constexpr std::array<std::string_view, 6> k_root_keys{
		"__type", "__version", "__guid", "__parent", "targets", "passes"
	};
	for (const auto& kv : data) {
		const std::string_view key{ kv.key().data(), kv.key().size() };
		if (std::ranges::find(k_root_keys, key) == k_root_keys.end()) {
			parse_problems.push_back(make_problem(get_tag(), "pipeline/unknown_field",
				"/" + res::json_pointer_token(key), std::format("unknown pipeline_desc field '{}'", key)));
		}
	}

	check_pipeline_targets_json(get_tag(), data, parse_problems);
	desc::schema_desc<pipeline_desc, desc::schema_kind::desc>::deserialize(desc_system, data);

	if (const json::value* passes_val = data.if_contains("passes")) {
		pipeline_passes_from_json(passes, *passes_val, "/passes", &parse_problems);
	} else {
		parse_problems.push_back(make_problem(get_tag(), "pipeline/invalid_passes", "/passes",
			"pipeline_desc must declare 'passes'"));
	}

	for (pipeline_problem& p : parse_problems) {
		if (!p.scope.is_valid()) {
			p.scope = get_tag();
		}
	}

	const bool any_parent = std::ranges::any_of(passes, [](const pipeline_pass_link& l) { return l.has_parent_key; });
	if (!any_parent) {
		auto inline_problems = resolve_pipeline_passes(desc_system, *this, {});
		parse_problems.insert(parse_problems.end(), inline_problems.begin(), inline_problems.end());
	}
}

const rnd::resolved_pipeline_pass* rnd::pipeline_desc::find_resolved_pass(std::string_view pass_name) const
{
	const auto it = std::ranges::find_if(resolved_passes, [&](const resolved_pipeline_pass& p) { return p.name == pass_name; });
	return it == resolved_passes.end() ? nullptr : &*it;
}

std::vector<rnd::pipeline_problem> rnd::resolve_pipeline_passes(desc::desc_system& desc_sys, pipeline_desc& pipeline,
	const pass_lookup_fn& find_pass)
{
	std::vector<pipeline_problem> problems;
	pipeline.resolved_passes.clear();
	pipeline.resolved_passes.reserve(pipeline.passes.size());

	const res::tag& scope = pipeline.get_tag();
	const std::string_view owner_protocol = scope.protocol();

	for (std::size_t i = 0; i < pipeline.passes.size(); ++i) {
		const pipeline_pass_link& link = pipeline.passes[i];
		const std::string pass_ptr = std::format("/passes/{}", i);

		resolved_pipeline_pass resolved;
		resolved.name = link.name;
		resolved.enabled = link.enabled;
		resolved.when = link.when;

		if (link.has_parent_key) {
			const std::string parent_ptr = pass_ptr + "/__parent";
			if (!link.parent.is_valid()) {
				problems.push_back(make_problem(scope, "pipeline/missing_parent", parent_ptr,
					"pass '__parent' is empty"));
				pipeline.resolved_passes.push_back(std::move(resolved));
				continue;
			}
			if (link.parent.protocol().empty()) {
				problems.push_back(make_problem(scope, "pipeline/invalid_reference", parent_ptr,
					res::no_protocol_reason(link.parent)));
				pipeline.resolved_passes.push_back(std::move(resolved));
				continue;
			}
			if (std::string ref_why = res::reference_problem(link.parent, owner_protocol); !ref_why.empty()) {
				problems.push_back(make_problem(scope, "pipeline/invalid_reference", parent_ptr, std::move(ref_why)));
				pipeline.resolved_passes.push_back(std::move(resolved));
				continue;
			}
			if (scope.is_valid() && link.parent == scope) {
				problems.push_back(make_problem(scope, "pipeline/cycle", parent_ptr,
					std::format("'__parent' cycle through '{}'", link.parent.view())));
				pipeline.resolved_passes.push_back(std::move(resolved));
				continue;
			}

			std::string failure_code;
			std::string failure_reason;
			const pass_desc* base_pass = find_pass ? find_pass(link.parent, &failure_code, &failure_reason) : nullptr;
			if (!base_pass) {
				problems.push_back(make_problem(scope,
					failure_code.empty() ? "pipeline/missing_parent" : std::string_view{ failure_code },
					parent_ptr,
					failure_reason.empty()
						? std::format("failed to load '__parent' '{}'", link.parent.view())
						: std::move(failure_reason)));
				pipeline.resolved_passes.push_back(std::move(resolved));
				continue;
			}
			base_pass->copy_to(resolved.pass);
		}

		if (const auto field_err = check_pass_json_fields(link.overrides, false)) {
			problems.push_back(make_problem(scope, "pipeline/invalid_pass", pass_ptr + field_err->first, field_err->second));
		}

		if (!link.overrides.empty()) {
			resolved.pass.deserialize(desc_sys, link.overrides);
		}

		pipeline.resolved_passes.push_back(std::move(resolved));
	}

	return problems;
}

std::vector<rnd::pipeline_problem> rnd::validate_pipeline(const pipeline_desc& pipeline,
	std::span<const std::string_view> known_primitives)
{
	std::vector<pipeline_problem> problems = pipeline.parse_problems;
	const res::tag& scope = pipeline.get_tag();
	for (pipeline_problem& existing : problems) {
		if (!existing.scope.is_valid()) {
			existing.scope = scope;
		}
	}

	for (const auto& [tname, tdesc] : pipeline.targets) {
		const std::string tptr = "/targets/" + res::json_pointer_token(tname);
		if (tname.empty() || tname == "view.color" || tname == "view.depth" || tname.starts_with("view.")) {
			problems.push_back(make_problem(scope, "pipeline/invalid_target_name", tptr,
				std::format("pipeline target name '{}' is reserved", tname)));
		}
		if (tdesc.camera.has_value()) {
			const bool wants_depth = *tdesc.camera == pipeline_camera_target_slot::depth_target;
			if (wants_depth && !is_depth_target_format(tdesc.format)) {
				problems.push_back(make_problem(scope, "pipeline/target_format", tptr + "/format",
					std::format("target '{}' bound to camera 'depth_target' must use a depth format", tname)));
			} else if (!wants_depth && !is_color_target_format(tdesc.format)) {
				problems.push_back(make_problem(scope, "pipeline/target_format", tptr + "/format",
					std::format("target '{}' bound to camera color slot must use a color format", tname)));
			}
		}
	}

	std::set<std::string, std::less<>> seen_names;
	std::map<std::string, std::uint32_t, std::less<>> written_combos;

	const std::size_t count = pipeline.passes.size();
	for (std::size_t i = 0; i < count; ++i) {
		const std::string pass_ptr = std::format("/passes/{}", i);
		const std::string& name = pipeline.passes[i].name;

		if (name.empty()) {
			problems.push_back(make_problem(scope, "pipeline/empty_pass_name", pass_ptr + "/name",
				"pass must have a non-empty 'name'"));
		} else if (!seen_names.insert(name).second) {
			problems.push_back(make_problem(scope, "pipeline/duplicate_pass_name", pass_ptr + "/name",
				std::format("duplicate pass name '{}'", name)));
		}

		if (i >= pipeline.resolved_passes.size()) {
			if (pipeline.passes[i].has_parent_key) {
				problems.push_back(make_problem(scope, "pipeline/unresolved_parent", pass_ptr + "/__parent",
					"pass '__parent' has not been resolved"));
			}
			continue;
		}

		const resolved_pipeline_pass& rpass = pipeline.resolved_passes[i];
		const pass_desc& pass = rpass.pass;

		if (!pass.primitive || pass.primitive->empty()) {
			problems.push_back(make_problem(scope, "pipeline/missing_primitive", pass_ptr + "/primitive",
				std::format("pass '{}' has no 'primitive'", name)));
			continue;
		}

		const std::string_view prim = *pass.primitive;
		if (std::ranges::find(known_primitives, prim) == known_primitives.end()) {
			problems.push_back(make_problem(scope, "pipeline/unknown_primitive", pass_ptr + "/primitive",
				std::format("unknown pass primitive '{}'", prim)));
			continue;
		}

		if (!rpass.enabled) {
			continue;
		}

		const std::uint32_t combos = active_view_combos(rpass.when);

		if (prim == "fullscreen") {
			const bool has_stages = pass.shader.has_value()
				&& pass.shader->vertex.has_value() && pass.shader->vertex->is_valid()
				&& pass.shader->fragment.has_value() && pass.shader->fragment->is_valid();
			if (!has_stages) {
				problems.push_back(make_problem(scope, "pipeline/missing_shader", pass_ptr + "/shader",
					std::format("fullscreen pass '{}' must declare both 'vertex' and 'fragment' shader stages", name)));
			}
		} else if (prim == "draw" && pass.shader && pass.shader->source == pass_shader_source::shader_pass) {
			if (!pass.shader->shader_pass || pass.shader->shader_pass->empty()) {
				problems.push_back(make_problem(scope, "pipeline/missing_shader_pass", pass_ptr + "/shader/shader_pass",
					std::format("draw pass '{}' with source 'shader_pass' must name 'shader_pass'", name)));
			}
		}

		std::set<std::string, std::less<>> sampled_in_pass;
		if (pass.inputs) {
			for (std::size_t m = 0; m < pass.inputs->size(); ++m) {
				const pass_input_desc& inp = (*pass.inputs)[m];
				const std::string iptr = std::format("{}/inputs/{}/name", pass_ptr, m);
				if (inp.name.empty() || inp.name == "view.color" || inp.name == "view.depth") {
					problems.push_back(make_problem(scope, "pipeline/unknown_target", iptr,
						std::format("input '{}' is not a declared pipeline temporary target", inp.name)));
					continue;
				}
				const auto t_it = pipeline.targets.find(inp.name);
				if (t_it == pipeline.targets.end()) {
					problems.push_back(make_problem(scope, "pipeline/unknown_target", iptr,
						std::format("pass '{}' reads unknown target '{}'", name, inp.name)));
					continue;
				}
				sampled_in_pass.insert(inp.name);
				const std::uint32_t written = written_combos.contains(inp.name) ? written_combos.at(inp.name) : 0u;
				if (written == 0u) {
					problems.push_back(make_problem(scope, "pipeline/unwritten_target", iptr,
						std::format("pass '{}' reads target '{}' before any earlier pass writes it", name, inp.name)));
				} else if ((combos & ~written) != 0u) {
					problems.push_back(make_problem(scope, "pipeline/reader_condition", iptr,
						std::format("pass '{}' reads target '{}' under broader 'when.view' conditions than its writers", name, inp.name)));
				}
			}
		}

		std::vector<std::string> color_writes;
		std::optional<std::string> depth_write;

		if (pass.targets && pass.targets->color) {
			const auto& colors = *pass.targets->color;
			if (colors.size() > driver::render_pass_desc::max_colors) {
				problems.push_back(make_problem(scope, "pipeline/too_many_targets", pass_ptr + "/targets/color",
					std::format("pass '{}' attaches {} color targets (at most {})", name, colors.size(),
						driver::render_pass_desc::max_colors)));
			}
			std::set<std::string, std::less<>> seen_colors;
			for (std::size_t m = 0; m < colors.size(); ++m) {
				const pass_color_target_desc& ct = colors[m];
				const std::string cptr = std::format("{}/targets/color/{}/name", pass_ptr, m);
				if (ct.name.empty()) {
					problems.push_back(make_problem(scope, "pipeline/unknown_target", cptr,
						"color target 'name' is empty"));
					continue;
				}
				if (!seen_colors.insert(ct.name).second) {
					problems.push_back(make_problem(scope, "pipeline/duplicate_target", cptr,
						std::format("pass '{}' attaches color target '{}' more than once", name, ct.name)));
					continue;
				}
				if (ct.name == "view.depth") {
					problems.push_back(make_problem(scope, "pipeline/target_format", cptr,
						"'view.depth' cannot be used as a color target"));
					continue;
				}
				if (ct.name != "view.color") {
					const auto t_it = pipeline.targets.find(ct.name);
					if (t_it == pipeline.targets.end()) {
						problems.push_back(make_problem(scope, "pipeline/unknown_target", cptr,
							std::format("pass '{}' writes unknown color target '{}'", name, ct.name)));
						continue;
					}
					if (!is_color_target_format(t_it->second.format)) {
						problems.push_back(make_problem(scope, "pipeline/target_format", cptr,
							std::format("depth target '{}' cannot be attached as a color target", ct.name)));
						continue;
					}
					if (sampled_in_pass.contains(ct.name)) {
						problems.push_back(make_problem(scope, "pipeline/read_write_hazard", cptr,
							std::format("pass '{}' both samples and writes target '{}'", name, ct.name)));
						continue;
					}
					if (ct.load == pass_load_op::load) {
						const std::uint32_t written = written_combos.contains(ct.name) ? written_combos.at(ct.name) : 0u;
						if (written == 0u) {
							problems.push_back(make_problem(scope, "pipeline/unwritten_target", cptr,
								std::format("pass '{}' loads color target '{}' before any earlier pass writes it", name, ct.name)));
						} else if ((combos & ~written) != 0u) {
							problems.push_back(make_problem(scope, "pipeline/reader_condition", cptr,
								std::format("pass '{}' loads color target '{}' under broader 'when.view' conditions than its writers", name, ct.name)));
						}
					}
					color_writes.push_back(ct.name);
				}
			}
		}

		if (pass.targets && pass.targets->depth) {
			const pass_depth_target_desc& dt = *pass.targets->depth;
			const std::string dptr = pass_ptr + "/targets/depth/name";
			if (!dt.name || dt.name->empty()) {
				problems.push_back(make_problem(scope, "pipeline/unknown_target", dptr,
					"depth target 'name' is empty"));
			} else if (*dt.name == "view.color") {
				problems.push_back(make_problem(scope, "pipeline/target_format", dptr,
					"'view.color' cannot be used as a depth target"));
			} else if (*dt.name == "view.depth") {
				if ((combos & k_combo_texture_view) != 0u) {
					problems.push_back(make_problem(scope, "pipeline/view_depth_on_texture", dptr,
						std::format("pass '{}' uses 'view.depth' without 'when.view.target_is_texture: false' (texture targets have no swapchain depth)", name)));
				}
			} else {
				const std::string& dname = *dt.name;
				const auto t_it = pipeline.targets.find(dname);
				if (t_it == pipeline.targets.end()) {
					problems.push_back(make_problem(scope, "pipeline/unknown_target", dptr,
						std::format("pass '{}' uses unknown depth target '{}'", name, dname)));
				} else if (!is_depth_target_format(t_it->second.format)) {
					problems.push_back(make_problem(scope, "pipeline/target_format", dptr,
						std::format("color target '{}' cannot be attached as a depth target", dname)));
				} else {
					const pass_load_op dload = dt.load.value_or(pass_load_op::load);
					const bool writes_depth = dload == pass_load_op::clear || dload == pass_load_op::camera
						|| (pass.state && pass.state->depth
							&& pass.state->depth->test.value_or(false)
							&& pass.state->depth->write.value_or(false));
					if (sampled_in_pass.contains(dname) && writes_depth) {
						problems.push_back(make_problem(scope, "pipeline/read_write_hazard", dptr,
							std::format("pass '{}' both samples and writes depth target '{}'", name, dname)));
					}
					if (dload == pass_load_op::load) {
						const std::uint32_t written = written_combos.contains(dname) ? written_combos.at(dname) : 0u;
						if (written == 0u) {
							problems.push_back(make_problem(scope, "pipeline/unwritten_target", dptr,
								std::format("pass '{}' loads depth target '{}' before any earlier pass writes it", name, dname)));
						} else if ((combos & ~written) != 0u) {
							problems.push_back(make_problem(scope, "pipeline/reader_condition", dptr,
								std::format("pass '{}' loads depth target '{}' under broader 'when.view' conditions than its writers", name, dname)));
						}
					}
					if (writes_depth) {
						depth_write = dname;
					}
				}
			}
		}

		if (prim == "fullscreen" && (!pass.targets || ((!pass.targets->color || pass.targets->color->empty()) && !pass.targets->depth))) {
			problems.push_back(make_problem(scope, "pipeline/missing_target", pass_ptr + "/targets",
				std::format("fullscreen pass '{}' attaches no output targets", name)));
		}

		for (const std::string& cw : color_writes) {
			written_combos[cw] |= combos;
		}
		if (depth_write) {
			written_combos[*depth_write] |= combos;
		}
	}

	return problems;
}

std::vector<rnd::pipeline_problem> rnd::pipeline_problems_of(const res::res_handle<pipeline_desc>& handle,
	std::span<const std::string_view> known_primitives)
{
	const res::tag scope = res::refused_tag(handle);
	if (handle.is_ready() && !handle.has_error()) {
		if (const auto loaded = handle.get()) {
			return validate_pipeline(*loaded, known_primitives);
		}
	}

	res::diagnostics_collector collector;
	handle.collect_into(collector);
	const std::vector<res::diagnostic> items = collector.items();

	const bool has_cycle = std::ranges::any_of(items, [](const res::diagnostic& d) {
		return d.kind == res::diagnostic_kind::cycle || d.reason.find("cycle") != std::string::npos;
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
