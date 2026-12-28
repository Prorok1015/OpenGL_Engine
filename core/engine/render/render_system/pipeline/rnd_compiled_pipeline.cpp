#include <snk/render/rnd_compiled_pipeline.h>
#include <snk/render/rnd_pipeline_pass_registry.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/common/engine_assert.h>
#include <snk/desc/desc_schema_ops.h>
#include <snk/desc/desc_system.h>
#include <snk/config/cfg_variables.h>
#include <snk/driver/rnd_bind_group.h>
#include <snk/driver/rnd_render_pass.h>
#include <snk/model_codec/res_reference.h>
#include <snk/resource/res_diagnostics.h>
#include <snk/resource/res_system.h>
#include "rnd_number_setting.h"
#include "rnd_pipeline_desc_adapter.h"

#include <algorithm>
#include <cstdint>
#include <exception>
#include <format>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
	bool writes_depth(const rnd::pass_desc& pass)
	{
		const rnd::pass_load_op load = pass.targets->depth->load.value_or(rnd::pass_load_op::load);
		return load == rnd::pass_load_op::clear || load == rnd::pass_load_op::camera
			|| (pass.state && pass.state->depth && pass.state->depth->test.value_or(false) && pass.state->depth->write.value_or(false));
	}

	// The kinds of views a condition holds for: bit i of the result is the view whose flags are i. A kind that cannot be (an
	// editor's camera is no view of the window: neither the main one nor one with overlays; the window takes no linear light) is
	// in none.
	std::uint32_t view_combos(const rnd::pass_view_condition_desc& wanted)
	{
		constexpr std::uint32_t kinds = 1u << std::size(rnd::k_view_conditions);
		static_assert(kinds <= 32);
		std::uint32_t combos = 0;
		for (std::uint32_t flags = 0; flags < kinds; ++flags) {
			rnd::pass_view_condition_desc view;
			bool holds = true;
			for (std::uint32_t i = 0; i < std::size(rnd::k_view_conditions); ++i) {
				const auto value = rnd::k_view_conditions[i].value;
				view.*value = ((flags >> i) & 1u) != 0u;
				holds = holds && (!(wanted.*value).has_value() || wanted.*value == view.*value);
			}
			const bool possible = !*view.editor_camera || (!*view.main_view && !*view.has_overlays);
			const bool shows = !*view.linear_output || *view.target_is_texture;
			if (holds && possible && shows) {
				combos |= 1u << flags;
			}
		}
		return combos;
	}

	std::uint32_t texture_view_combos()
	{
		rnd::pass_view_condition_desc texture;
		texture.target_is_texture = true;
		return view_combos(texture);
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

	bool is_param_name(std::string_view name)
	{
		const auto letter = [](char c) { return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); };
		return !name.empty() && letter(name.front()) && name.front() != '_' && !name.starts_with("gl_") && name.find("__") == std::string_view::npos
			&& std::ranges::all_of(name, [&](char c) { return letter(c) || (c >= '0' && c <= '9'); });
	}

	std::uint32_t written_in(const std::map<std::string, std::uint32_t, std::less<>>& written, std::string_view name)
	{
		const auto it = written.find(name);
		return it == written.end() ? 0u : it->second;
	}

	// The two are of one size in every view. The whole of another target is as large as that one.
	bool are_of_one_size(const rnd::pipeline_desc& pipeline, const rnd::pipeline_target_desc& first, const rnd::pipeline_target_desc& second)
	{
		const auto size_of = [&pipeline](const rnd::pipeline_target_desc& target) {
			const rnd::pipeline_target_desc* sized = &target;
			for (std::size_t steps = 0; steps < rnd::k_max_target_chain && sized->scale == 1.f; ++steps) {
				const auto next = pipeline.targets.find(sized->of);
				if (next == pipeline.targets.end()) break;
				sized = &next->second;
			}
			return std::tie(sized->size, sized->resolution, sized->scale, sized->of, sized->height);
		};
		return size_of(first) == size_of(second);
	}

	// Whether the `of` of `target` leads through too many targets, which one that is a part of itself does.
	bool has_long_chain(const rnd::pipeline_desc& pipeline, const rnd::pipeline_target_desc& target)
	{
		const rnd::pipeline_target_desc* base = &target;
		for (std::size_t steps = 0; steps <= rnd::k_max_target_chain; ++steps) {
			const auto next = pipeline.targets.find(base->of);
			if (base->of.empty() || next == pipeline.targets.end()) {
				return false;
			}
			base = &next->second;
		}
		return true;
	}

	void check_settings(const rnd::pipeline_desc& pipeline, std::vector<rnd::pipeline_problem>& problems)
	{
		for (const auto& [name, setting] : pipeline.settings) {
			const std::string pointer = "/settings/" + res::json_pointer_token(name);
			const auto refuse = [&](std::string_view field, std::string message) {
				problems.push_back(make_problem(pipeline.get_tag(), "pipeline/invalid_setting", pointer + std::string{ field }, std::move(message)));
			};
			if (name.empty()) {
				refuse("", "a setting has a name");
			}
			// A project's pipeline reads nothing of the configuration but what is the renderer's.
			if (!setting.key.starts_with(rnd::k_setting_key_prefix) || setting.key.size() == rnd::k_setting_key_prefix.size()) {
				refuse("/key", std::format("setting '{}' reads '{}': the key of a setting starts with {}", name, setting.key, rnd::k_setting_key_prefix));
			}
			if (!(setting.min >= -rnd::k_max_setting_value && setting.max <= rnd::k_max_setting_value && setting.min < setting.max)) {
				refuse("/max", std::format("setting '{}' needs a min below its max, both from {} to {}", name, -rnd::k_max_setting_value, rnd::k_max_setting_value));
			} else if (!(setting.default_value >= setting.min && setting.default_value <= setting.max)) {
				refuse("/default", std::format("the default of setting '{}' is not from {} to {}", name, setting.min, setting.max));
			}
		}
	}

	// The names a pass takes from the pipeline's settings, by its params and its conditions.
	void check_setting_names(const rnd::pipeline_desc& pipeline, const rnd::compiled_pipeline_pass& pass, std::vector<rnd::pipeline_problem>& problems)
	{
		const auto check = [&](std::string_view name, const std::string& pointer) {
			if (pipeline.settings.contains(name)) return;
			problems.push_back(make_problem(pipeline.get_tag(), "pipeline/undeclared_setting", pointer,
				std::format("pass '{}' takes '{}', which the \"settings\" of the pipeline do not declare", pass.link_name, name)));
		};
		if (!rnd::is_module_pass_type(pass.pass.primitive.value_or(std::string{}))) {
			for (const auto& [param, value] : pass.pass.params) {
				if (const std::string_view name = value.setting(); !name.empty()) {
					check(name, pass.pointer + "/params/" + res::json_pointer_token(param));
				}
			}
		}
		for (std::size_t i = 0; pass.when && i < pass.when->settings.size(); ++i) {
			if (const std::string& name = pass.when->settings[i].setting; !name.empty()) {
				check(name, std::format("{}/when/settings/{}/setting", pass.pointer, i));
			}
		}
	}

	void check_scale(const rnd::pipeline_desc& pipeline, const std::string& name, const rnd::pipeline_target_desc& target, const std::string& pointer,
		std::vector<rnd::pipeline_problem>& problems)
	{
		const res::tag& scope = pipeline.get_tag();
		if (target.size != rnd::pipeline_target_size_mode::scaled) {
			if (target.scale != 0.f || !target.of.empty()) {
				problems.push_back(make_problem(scope, "pipeline/target_size", pointer + (target.scale != 0.f ? "/scale" : "/of"),
					std::format("target '{}' has a scale and another size: say \"size\": \"scaled\"", name)));
			}
			return;
		}
		if (!(target.scale >= rnd::k_min_target_scale && target.scale <= 1.f)) {
			problems.push_back(make_problem(scope, "pipeline/target_size", pointer + "/scale",
				std::format("scaled target '{}' needs a scale of {} to 1", name, rnd::k_min_target_scale)));
		}
		if (target.of.empty()) {
			return;
		}
		const auto base = pipeline.targets.find(target.of);
		if (base == pipeline.targets.end() || (base->second.size != rnd::pipeline_target_size_mode::scaled
				&& base->second.size != rnd::pipeline_target_size_mode::fixed_height)) {
			problems.push_back(make_problem(scope, "pipeline/target_size", pointer + "/of",
				std::format("target '{}' is a part of '{}', which is no scaled or fixed_height target of the pipeline", name, target.of)));
		} else if (has_long_chain(pipeline, target)) {
			problems.push_back(make_problem(scope, "pipeline/target_size", pointer + "/of",
				std::format("target '{}' is a part of itself, or of a chain of more than {} targets, by '{}'", name, rnd::k_max_target_chain, target.of)));
		}
	}

	// Why the two targets of a repeat group cannot change names; empty when they can.
	std::string swap_problem(const rnd::pipeline_desc& pipeline, const std::vector<std::string>& swap)
	{
		if (swap.empty()) {
			return {};
		}
		if (swap.size() != 2 || swap[0] == swap[1]) {
			return "'swap' names two targets";
		}
		const auto first = pipeline.targets.find(swap[0]);
		const auto second = pipeline.targets.find(swap[1]);
		if (first == pipeline.targets.end() || second == pipeline.targets.end()) {
			return "'swap' names targets of the pipeline";
		}
		if (first->second.camera || second->second.camera) {
			return "a target bound to the camera cannot be swapped";
		}
		if (first->second.format != second->second.format || first->second.size != second->second.size
			|| !are_of_one_size(pipeline, first->second, second->second) || first->second.sampler != second->second.sampler) {
			return "swapped targets have one format, size and sampler";
		}
		return {};
	}

	// The driver's limits and value ranges a pass must keep whether or not it is enabled: a desc is untrusted data.
	void check_pass_limits(const rnd::pass_desc& pass, const std::string& pass_ptr, const std::string& name, const res::tag& scope,
		std::vector<rnd::pipeline_problem>& problems)
	{
		const std::size_t colors = pass.targets && pass.targets->color ? pass.targets->color->size() : 0u;
		const std::size_t max_blends = std::min(colors, rnd::driver::render_pass_desc::max_colors);
		if (pass.state && pass.state->blend && pass.state->blend->size() > max_blends) {
			problems.push_back(make_problem(scope, "pipeline/blend_count", pass_ptr + "/state/blend",
				std::format("pass '{}' has {} blend states for {} color targets (the driver has at most {})", name,
					pass.state->blend->size(), colors, rnd::driver::render_pass_desc::max_colors)));
		}

		// The schema of a module's type judges its params.
		if (!rnd::is_module_pass_type(pass.primitive.value_or(std::string{}))) {
			if (pass.params.size() > rnd::k_max_pass_params) {
				problems.push_back(make_problem(scope, "pipeline/invalid_param", pass_ptr + "/params",
					std::format("pass '{}' has {} params (at most {})", name, pass.params.size(), rnd::k_max_pass_params)));
			}
			for (const auto& [param, value] : pass.params) {
				if (!is_param_name(param)) {
					problems.push_back(make_problem(scope, "pipeline/invalid_param", pass_ptr + "/params/" + res::json_pointer_token(param),
						std::format("pass '{}': '{}' is no GLSL identifier", name, param)));
				}
				if (!value.numbers() && value.setting().empty()) {
					problems.push_back(make_problem(scope, "pipeline/invalid_param", pass_ptr + "/params/" + res::json_pointer_token(param),
						std::format("pass '{}': param '{}' is a number, a list of 1 to 4 numbers or {{\"setting\": name}}", name, param)));
				}
			}
			if (!pass.params.empty() && pass.primitive != "fullscreen") {
				problems.push_back(make_problem(scope, "pipeline/invalid_param", pass_ptr + "/params",
					std::format("pass '{}': only a fullscreen pass and a pass of a module take 'params'", name)));
			}
		}

		if (pass.encodes && pass.primitive != "fullscreen") {
			problems.push_back(make_problem(scope, "pipeline/invalid_encodes", pass_ptr + "/encodes",
				std::format("pass '{}': only a fullscreen pass takes 'encodes'", name)));
		}
		if (pass.source && pass.primitive != "composite") {
			problems.push_back(make_problem(scope, "pipeline/invalid_source", pass_ptr + "/source",
				std::format("pass '{}': only a composite pass takes 'source'", name)));
		}

		if (pass.inputs) {
			// Pass inputs are bound in the pass set, which has only this many texture slots.
			constexpr std::uint32_t max_slots = rnd::driver::per_type_binding_table.slots(rnd::driver::pass_set,
				rnd::driver::binding_type::texture);
			std::map<std::uint32_t, std::size_t> slots;
			for (std::size_t m = 0; m < pass.inputs->size(); ++m) {
				const rnd::pass_input_desc& input = (*pass.inputs)[m];
				const std::uint32_t slot = input.slot.value_or(static_cast<std::uint32_t>(m));
				const std::string sptr = std::format("{}/inputs/{}{}", pass_ptr, m, input.slot ? "/slot" : "");
				if (slot >= max_slots) {
					problems.push_back(make_problem(scope, "pipeline/input_slot_range", sptr,
						std::format("pass '{}' samples '{}' at slot {} (the pass set has {} texture slots)", name, input.name, slot, max_slots)));
				} else if (const auto [it, inserted] = slots.emplace(slot, m); !inserted) {
					problems.push_back(make_problem(scope, "pipeline/duplicate_input_slot", sptr,
						std::format("pass '{}' samples inputs {} and {} at the same slot {}", name, it->second, m, slot)));
				}
			}
		}

		if (pass.targets && pass.targets->depth && pass.targets->depth->clear_value) {
			const float clear = *pass.targets->depth->clear_value;
			if (!(clear >= 0.f && clear <= 1.f)) {
				problems.push_back(make_problem(scope, "pipeline/depth_clear_range", pass_ptr + "/targets/depth/clear_value",
					std::format("pass '{}' clears depth to {}, outside [0, 1]", name, clear)));
			}
		}
	}

	// `resolved[i]` is false for a link whose parent did not resolve: its problem is already reported.
	void validate(const rnd::pipeline_desc& pipeline, const std::vector<rnd::compiled_pipeline_pass>& passes,
		const std::vector<bool>& resolved, std::vector<rnd::pipeline_problem>& problems)
	{
		const res::tag& scope = pipeline.get_tag();
		check_settings(pipeline, problems);

		for (const auto& [tname, tdesc] : pipeline.targets) {
			const std::string tptr = "/targets/" + res::json_pointer_token(tname);
			if (tname.empty() || tname.starts_with("view.")) {
				problems.push_back(make_problem(scope, "pipeline/invalid_target_name", tptr,
					std::format("pipeline target name '{}' is reserved", tname)));
			}
			const bool fixed = tdesc.size == rnd::pipeline_target_size_mode::fixed;
			check_scale(pipeline, tname, tdesc, tptr, problems);
			if (fixed && (tdesc.resolution < 1 || tdesc.resolution > rnd::k_max_target_resolution)) {
				problems.push_back(make_problem(scope, "pipeline/target_size", tptr + "/resolution",
					std::format("fixed target '{}' needs a resolution of 1 to {}", tname, rnd::k_max_target_resolution)));
			} else if (!fixed && tdesc.resolution != 0) {
				problems.push_back(make_problem(scope, "pipeline/target_size", tptr + "/resolution",
					std::format("target '{}' has a resolution and no fixed size: say \"size\": \"fixed\"", tname)));
			}
			const bool has_rows = tdesc.size == rnd::pipeline_target_size_mode::fixed_height;
			if (has_rows && (tdesc.height < 1 || tdesc.height > rnd::k_max_target_resolution)) {
				problems.push_back(make_problem(scope, "pipeline/target_size", tptr + "/height",
					std::format("fixed_height target '{}' needs a height of 1 to {}", tname, rnd::k_max_target_resolution)));
			} else if (!has_rows && tdesc.height != 0) {
				problems.push_back(make_problem(scope, "pipeline/target_size", tptr + "/height",
					std::format("target '{}' has a height and another size: say \"size\": \"fixed_height\"", tname)));
			}
			// A camera's own targets are as large as its view.
			if (tdesc.size != rnd::pipeline_target_size_mode::view && tdesc.camera.has_value()) {
				problems.push_back(make_problem(scope, "pipeline/target_size", tptr + "/camera",
					std::format("target '{}' has a size of its own and cannot be bound to the camera", tname)));
			}
			if (tdesc.sampler && tdesc.sampler->compare && tdesc.camera.has_value()) {
				problems.push_back(make_problem(scope, "pipeline/target_format", tptr + "/sampler/compare",
					std::format("target '{}' compares depth: it cannot be the camera's own depth", tname)));
			}
			if (tdesc.sampler && tdesc.sampler->compare && !rnd::is_depth_target_format(tdesc.format)) {
				problems.push_back(make_problem(scope, "pipeline/target_format", tptr + "/sampler/compare",
					std::format("target '{}' compares depth and has no depth format", tname)));
			}
			if (tdesc.camera.has_value()) {
				const bool wants_depth = *tdesc.camera == rnd::pipeline_camera_target_slot::depth_target;
				if (wants_depth && !rnd::is_depth_target_format(tdesc.format)) {
					problems.push_back(make_problem(scope, "pipeline/target_format", tptr + "/format",
						std::format("target '{}' bound to camera 'depth_target' must use a depth format", tname)));
				} else if (!wants_depth && !rnd::is_color_target_format(tdesc.format)) {
					problems.push_back(make_problem(scope, "pipeline/target_format", tptr + "/format",
						std::format("target '{}' bound to camera color slot must use a color format", tname)));
				}
			}
		}

		std::set<std::string, std::less<>> seen_names;
		std::map<std::string, std::uint32_t, std::less<>> written_combos;

		for (std::size_t i = 0; i < passes.size(); ++i) {
			const rnd::compiled_pipeline_pass& cpass = passes[i];
			const std::string& pass_ptr = cpass.pointer;
			// Messages speak of the file: the runs of a repeated pass say one thing of one place.
			const std::string& name = cpass.link_name;
			const auto shown = [&cpass](std::string_view target) -> std::string_view {
				const auto found = cpass.file_targets.find(target);
				return found != cpass.file_targets.end() ? std::string_view{ found->second } : target;
			};

			// A repeated name may meet a literal "<name>#<i>"; the names of the file are checked before the expansion.
			if (!cpass.name.empty() && !seen_names.insert(cpass.name).second
				&& std::ranges::none_of(problems, [&pass_ptr](const rnd::pipeline_problem& problem) {
					return problem.code == "pipeline/duplicate_pass_name" && problem.json_pointer == pass_ptr + "/name";
				})) {
				problems.push_back(make_problem(scope, "pipeline/duplicate_pass_name", pass_ptr + "/name",
					std::format("duplicate pass name '{}'", cpass.name)));
			}

			if (!resolved[i]) {
				continue;
			}
			const rnd::pass_desc& pass = cpass.pass;

			if (!pass.primitive || pass.primitive->empty()) {
				problems.push_back(make_problem(scope, "pipeline/missing_primitive", pass_ptr + "/primitive",
					std::format("pass '{}' has no 'primitive'", name)));
				continue;
			}
			const std::string_view prim = *pass.primitive;
			if (!rnd::is_module_pass_type(prim)
				&& std::ranges::find(rnd::k_default_pipeline_primitives, prim) == std::end(rnd::k_default_pipeline_primitives)) {
				problems.push_back(make_problem(scope, "pipeline/unknown_primitive", pass_ptr + "/primitive",
					std::format("unknown pass primitive '{}'", prim)));
				continue;
			}
			if (pass.filter && pass.filter->layers && !rnd::layer_mask_of(*pass.filter->layers)) {
				problems.push_back(make_problem(scope, "pipeline/invalid_layers", pass_ptr + "/filter/layers",
					std::format("pass '{}': 'layers' is \"all\" or layer numbers 0 to 31 with commas between (\"0,5\"), not \"{}\"", name,
						*pass.filter->layers)));
			}
			check_pass_limits(pass, pass_ptr, name, scope, problems);
			check_setting_names(pipeline, cpass, problems);
			if (!cpass.enabled) {
				continue;
			}

			const std::uint32_t combos = rnd::views_of(cpass);
			if (combos == 0u) {
				problems.push_back(make_problem(scope, "pipeline/impossible_condition", pass_ptr + "/when/view",
					std::format("pass '{}' never runs: an editor's camera is neither the main view nor one with overlays, and the window takes no linear light", name)));
				continue;
			}

			if (prim == "fullscreen") {
				const bool has_stages = pass.shader.has_value()
					&& pass.shader->vertex.has_value() && pass.shader->vertex->is_valid()
					&& pass.shader->fragment.has_value() && pass.shader->fragment->is_valid();
				if (!has_stages) {
					problems.push_back(make_problem(scope, "pipeline/missing_shader", pass_ptr + "/shader",
						std::format("fullscreen pass '{}' must declare both 'vertex' and 'fragment' shader stages", name)));
				}
			} else if (prim == "draw" && pass.shader && pass.shader->source == rnd::pass_shader_source::shader_pass) {
				if (!pass.shader->shader_pass || pass.shader->shader_pass->empty()) {
					problems.push_back(make_problem(scope, "pipeline/missing_shader_pass", pass_ptr + "/shader/shader_pass",
						std::format("draw pass '{}' with source 'shader_pass' must name 'shader_pass'", name)));
				}
			}

			if (prim == "composite" && !pass.source) {
				problems.push_back(make_problem(scope, "pipeline/missing_source", pass_ptr + "/source",
					std::format("composite pass '{}' must name its 'source': \"overlays\"", name)));
			}

			// A target read under a view where none of its writers ran would hold another view's (or no) data.
			const auto check_written = [&](std::string_view target, const std::string& ptr, std::string_view what) {
				const std::uint32_t written = written_in(written_combos, target);
				if (written == 0u) {
					problems.push_back(make_problem(scope, "pipeline/unwritten_target", ptr,
						std::format("pass '{}' {} '{}' before any earlier pass writes it", name, what, shown(target))));
				} else if ((combos & ~written) != 0u) {
					problems.push_back(make_problem(scope, "pipeline/reader_condition", ptr,
						std::format("pass '{}' {} '{}' under broader 'when.view' conditions than its writers", name, what, shown(target))));
				}
			};

			std::map<rnd::pipeline_camera_target_slot, std::string> camera_slots;
			const auto check_camera_slot = [&](const std::string& target, const std::string& ptr) {
				const auto t_it = pipeline.targets.find(target);
				if (t_it == pipeline.targets.end() || !t_it->second.camera) {
					return;
				}
				const auto [slot_it, inserted] = camera_slots.emplace(*t_it->second.camera, target);
				if (!inserted) {
					problems.push_back(make_problem(scope, "pipeline/duplicate_camera_slot", ptr,
						std::format("pass '{}' attaches '{}' and '{}', both bound to camera '{}'", name, slot_it->second, target,
							boost::describe::enum_to_string(*t_it->second.camera, "?"))));
				}
			};

			std::set<std::string, std::less<>> sampled_in_pass;
			if (pass.inputs) {
				for (std::size_t m = 0; m < pass.inputs->size(); ++m) {
					const rnd::pass_input_desc& input = (*pass.inputs)[m];
					const std::string iptr = std::format("{}/inputs/{}/name", pass_ptr, m);
					if (!pipeline.targets.contains(input.name)) {
						problems.push_back(make_problem(scope, "pipeline/unknown_target", iptr,
							std::format("pass '{}' reads '{}', which is no pipeline target", name, input.name)));
						continue;
					}
					sampled_in_pass.insert(input.name);
					check_written(input.name, iptr, "reads target");
				}
			}

			// The attachments of one pass are of one size; `view.color` and `view.depth` are of the view's.
			const rnd::pipeline_target_desc view_sized{};
			const rnd::pipeline_target_desc* attached = nullptr;
			const auto check_side = [&](std::string_view target, const std::string& ptr) {
				const auto found = pipeline.targets.find(target);
				const rnd::pipeline_target_desc& sized = found != pipeline.targets.end() ? found->second : view_sized;
				if (attached && !are_of_one_size(pipeline, *attached, sized)) {
					problems.push_back(make_problem(scope, "pipeline/target_size", ptr,
						std::format("pass '{}' attaches targets of different sizes", name)));
				}
				attached = &sized;
			};
			if (pass.targets && pass.targets->color) {
				for (std::size_t m = 0; m < pass.targets->color->size(); ++m) {
					check_side((*pass.targets->color)[m].name, std::format("{}/targets/color/{}/name", pass_ptr, m));
				}
			}
			if (pass.targets && pass.targets->depth && pass.targets->depth->name) {
				check_side(*pass.targets->depth->name, pass_ptr + "/targets/depth/name");
			}

			// "camera" keeps what is there when the camera clears nothing, and a target of its own size holds another view's picture.
			const auto check_clear = [&](std::string_view target, rnd::pass_load_op load, const std::string& ptr) {
				const auto found = pipeline.targets.find(target);
				if (load == rnd::pass_load_op::camera && found != pipeline.targets.end()
					&& found->second.size != rnd::pipeline_target_size_mode::view) {
					problems.push_back(make_problem(scope, "pipeline/target_size", ptr,
						std::format("pass '{}' loads a target of its own size by the camera's clear: say \"clear\" or \"load\"", name)));
				}
			};
			if (pass.targets && pass.targets->color) {
				for (std::size_t m = 0; m < pass.targets->color->size(); ++m) {
					const rnd::pass_color_target_desc& color = (*pass.targets->color)[m];
					check_clear(color.name, color.load, std::format("{}/targets/color/{}/load", pass_ptr, m));
				}
			}
			if (pass.targets && pass.targets->depth && pass.targets->depth->name) {
				check_clear(*pass.targets->depth->name, pass.targets->depth->load.value_or(rnd::pass_load_op::load),
					pass_ptr + "/targets/depth/load");
			}

			// The shadow queue is drawn with the light's matrices: into a map of its own size, never into a view.
			if (pass.filter && pass.filter->queue == rnd::pass_filter_queue::shadow) {
				const bool into_fixed = pass.targets && pass.targets->depth && pass.targets->depth->name && [&] {
					const auto found = pipeline.targets.find(*pass.targets->depth->name);
					return found != pipeline.targets.end() && found->second.size == rnd::pipeline_target_size_mode::fixed;
				}();
				if (!into_fixed) {
					problems.push_back(make_problem(scope, "pipeline/target_size", pass_ptr + "/targets",
						std::format("pass '{}' draws the shadow queue: its depth target has to be a \"size\": \"fixed\" one", name)));
				}
			}

			std::vector<std::string> color_writes;
			std::optional<std::string> depth_write;
			// Of the window, and of the pipeline: a view of the window cannot have both in one pass.
			bool window_target = false;
			std::string texture_target;

			if (pass.targets && pass.targets->color) {
				const auto& colors = *pass.targets->color;
				if (colors.size() > rnd::driver::render_pass_desc::max_colors) {
					problems.push_back(make_problem(scope, "pipeline/too_many_targets", pass_ptr + "/targets/color",
						std::format("pass '{}' attaches {} color targets (at most {})", name, colors.size(),
							rnd::driver::render_pass_desc::max_colors)));
				}
				std::set<std::string, std::less<>> seen_colors;
				for (std::size_t m = 0; m < colors.size(); ++m) {
					const rnd::pass_color_target_desc& ct = colors[m];
					const std::string cptr = std::format("{}/targets/color/{}/name", pass_ptr, m);
					if (ct.name.empty()) {
						problems.push_back(make_problem(scope, "pipeline/unknown_target", cptr, "color target 'name' is empty"));
						continue;
					}
					if (!seen_colors.insert(ct.name).second) {
						problems.push_back(make_problem(scope, "pipeline/duplicate_target", cptr,
							std::format("pass '{}' attaches color target '{}' more than once", name, shown(ct.name))));
						continue;
					}
					if (ct.name == "view.depth") {
						problems.push_back(make_problem(scope, "pipeline/target_format", cptr,
							"'view.depth' cannot be used as a color target"));
						continue;
					}
					if (ct.name == "view.color") {
						window_target = true;
						continue;
					}
					const auto t_it = pipeline.targets.find(ct.name);
					if (t_it == pipeline.targets.end()) {
						problems.push_back(make_problem(scope, "pipeline/unknown_target", cptr,
							std::format("pass '{}' writes unknown color target '{}'", name, ct.name)));
						continue;
					}
					if (!rnd::is_color_target_format(t_it->second.format)) {
						problems.push_back(make_problem(scope, "pipeline/target_format", cptr,
							std::format("depth target '{}' cannot be attached as a color target", shown(ct.name))));
						continue;
					}
					if (sampled_in_pass.contains(ct.name)) {
						problems.push_back(make_problem(scope, "pipeline/read_write_hazard", cptr,
							std::format("pass '{}' both samples and writes target '{}'", name, shown(ct.name))));
						continue;
					}
					if (ct.load == rnd::pass_load_op::load) {
						check_written(ct.name, cptr, "loads color target");
					}
					check_camera_slot(ct.name, cptr);
					color_writes.push_back(ct.name);
					if (texture_target.empty()) texture_target = shown(ct.name);
				}
			}

			if (pass.targets && pass.targets->depth) {
				const rnd::pass_depth_target_desc& dt = *pass.targets->depth;
				const std::string dptr = pass_ptr + "/targets/depth/name";
				if (!dt.name || dt.name->empty()) {
					problems.push_back(make_problem(scope, "pipeline/unknown_target", dptr, "depth target 'name' is empty"));
				} else if (*dt.name == "view.color") {
					problems.push_back(make_problem(scope, "pipeline/target_format", dptr,
						"'view.color' cannot be used as a depth target"));
				} else if (*dt.name == "view.depth") {
					window_target = true;
					if ((combos & texture_view_combos()) != 0u) {
						problems.push_back(make_problem(scope, "pipeline/view_depth_on_texture", dptr,
							std::format("pass '{}' uses 'view.depth' without 'when.view.target_is_texture: false' (a texture target has no view depth)", name)));
					}
				} else {
					const std::string& dname = *dt.name;
					const auto t_it = pipeline.targets.find(dname);
					if (t_it == pipeline.targets.end()) {
						problems.push_back(make_problem(scope, "pipeline/unknown_target", dptr,
							std::format("pass '{}' uses unknown depth target '{}'", name, dname)));
					} else if (!rnd::is_depth_target_format(t_it->second.format)) {
						problems.push_back(make_problem(scope, "pipeline/target_format", dptr,
							std::format("color target '{}' cannot be attached as a depth target", shown(dname))));
					} else {
						const rnd::pass_load_op dload = dt.load.value_or(rnd::pass_load_op::load);
						const bool writes = writes_depth(pass);
						if (sampled_in_pass.contains(dname) && writes) {
							problems.push_back(make_problem(scope, "pipeline/read_write_hazard", dptr,
								std::format("pass '{}' both samples and writes depth target '{}'", name, shown(dname))));
						}
						if (dload == rnd::pass_load_op::load) {
							check_written(dname, dptr, "loads depth target");
						}
						check_camera_slot(dname, dptr);
						if (texture_target.empty()) texture_target = shown(dname);
						if (writes) {
							depth_write = dname;
						}
					}
				}
			}

			if (window_target && !texture_target.empty() && (combos & ~texture_view_combos()) != 0u) {
				problems.push_back(make_problem(scope, "pipeline/screen_with_texture", pass_ptr + "/targets",
					std::format("pass '{}' attaches the window and the target '{}' in a view of the window, which has only its own colour "
						"and depth: use 'view.depth' under 'when.view.target_is_texture: false', and '{}' under 'true'", name,
						texture_target, texture_target)));
			}

			if (prim == "clear") {
				const auto keeps = [](rnd::pass_load_op load) { return load == rnd::pass_load_op::load; };
				const bool keeps_something = pass.targets
					&& ((pass.targets->color && std::ranges::any_of(*pass.targets->color, keeps, &rnd::pass_color_target_desc::load))
						|| (pass.targets->depth && keeps(pass.targets->depth->load.value_or(rnd::pass_load_op::load))));
				if (keeps_something) {
					problems.push_back(make_problem(scope, "pipeline/clear_without_clear", pass_ptr + "/targets",
						std::format("clear pass '{}' must give every target 'load': 'clear' or 'camera'", name)));
				}
			}

			const bool attaches_nothing = !pass.targets
				|| ((!pass.targets->color || pass.targets->color->empty()) && !pass.targets->depth);
			if ((prim == "fullscreen" || prim == "draw" || prim == "clear" || prim == "composite") && attaches_nothing) {
				problems.push_back(make_problem(scope, "pipeline/missing_target", pass_ptr + "/targets",
					std::format("{} pass '{}' attaches no output targets", prim, name)));
			}

			for (const std::string& cw : color_writes) {
				written_combos[cw] |= combos;
			}
			if (depth_write) {
				written_combos[*depth_write] |= combos;
			}
		}
	}
}

rnd::compiled_pipeline rnd::compile_pipeline(desc::desc_system& desc_system, const pipeline_desc& pipeline,
	const pass_lookup_fn& find_pass, const setting_lookup_fn& setting)
{
	compiled_pipeline out;
	out.source = pipeline.get_tag();
	out.color = pipeline.color;
	out.targets = pipeline.targets;
	out.numbers.reserve(pipeline.settings.size());
	for (const auto& [name, declared] : pipeline.settings) {
		// The configuration is the main thread's, and a load checks the pipeline on another one.
		out.numbers.push_back({ name, declared, setting ? read_number_setting(declared) : setting_reading{ declared.default_value } });
	}
	std::vector<bool> resolved;

	const res::tag& scope = out.source;
	// The target each name means now: a repeat group exchanges two of them, for the rest of the pipeline.
	std::map<std::string, std::string, std::less<>> renamed;
	const auto rename = [&renamed](std::string& name) {
		if (const auto found = renamed.find(name); found != renamed.end()) {
			name = found->second;
		}
	};
	const auto add_pass = [&](const pipeline_pass_link& link, std::string pointer, std::string name,
		std::set<std::string>* writes = nullptr) {
		compiled_pipeline_pass& pass = out.passes.emplace_back();
		resolved.push_back(true);
		pass.name = std::move(name);
		pass.link_name = link.name;
		pass.pointer = std::move(pointer);
		pass.enabled = link.enabled;
		pass.off_in_file = !link.enabled;
		pass.when = link.when;
		// Without a lookup every condition holds: a load checks the pipeline with all its passes.
		if (setting && link.when) {
			for (const pass_setting_condition_desc& condition : link.when->settings) {
				if (!condition.setting.empty()) {
					const auto number = std::ranges::find(out.numbers, condition.setting, &number_condition::name);
					pass.enabled = pass.enabled && number != out.numbers.end() && number->read.value != 0.f;
					continue;
				}
				auto known = std::ranges::find_if(out.settings, [&condition](const setting_condition& other) {
					return other.key == condition.key && other.wanted == condition.equals.value;
				});
				if (known == out.settings.end()) {
					known = out.settings.insert(known, setting_condition{ condition.key, condition.equals.value,
						setting(condition.key, condition.equals.value) });
				}
				pass.enabled = pass.enabled && known->matched.value_or(false);
			}
		}

		if (link.has_parent_key) {
			const std::string parent_ptr = pass.pointer + "/__parent";
			const auto refuse = [&](std::string_view code, std::string message) {
				out.problems.push_back(make_problem(scope, code, parent_ptr, std::move(message)));
				resolved.back() = false;
			};
			if (!link.parent.is_valid()) {
				refuse("pipeline/missing_parent", "pass '__parent' is empty");
				return;
			}
			if (link.parent.protocol().empty()) {
				refuse("pipeline/invalid_reference", res::no_protocol_reason(link.parent));
				return;
			}
			if (std::string why = res::reference_problem(link.parent, scope.protocol()); !why.empty()) {
				refuse("pipeline/invalid_reference", std::move(why));
				return;
			}
			if (scope.is_valid() && link.parent == scope) {
				const res::tag chain[] = { scope, scope };
				refuse("pipeline/cycle", std::format("'__parent' cycle: {}", format_parent_chain(chain)));
				return;
			}
			std::string failure;
			const pass_desc* parent = find_pass ? find_pass(link.parent, failure) : nullptr;
			if (!parent) {
				refuse("pipeline/missing_parent",
					failure.empty() ? std::format("failed to load '__parent' '{}'", link.parent.view()) : std::move(failure));
				return;
			}
			parent->copy_to(pass.pass);
		}

		if (!link.overrides.empty()) {
			pass.pass.deserialize(desc_system, link.overrides);
		}

		if (writes && pass.enabled && pass.pass.targets) {
			if (pass.pass.targets->color) {
				for (const pass_color_target_desc& color : *pass.pass.targets->color) writes->insert(color.name);
			}
			if (pass.pass.targets->depth && pass.pass.targets->depth->name) {
				writes->insert(*pass.pass.targets->depth->name);
			}
		}

		if (renamed.empty()) {
			return;
		}
		const auto exchange = [&](std::string& target) {
			const std::string in_file = target;
			rename(target);
			if (target != in_file) pass.file_targets.emplace(target, in_file);
		};
		if (pass.pass.inputs) {
			for (pass_input_desc& input : *pass.pass.inputs) exchange(input.name);
		}
		if (pass.pass.targets && pass.pass.targets->color) {
			for (pass_color_target_desc& color : *pass.pass.targets->color) exchange(color.name);
		}
		if (pass.pass.targets && pass.pass.targets->depth && pass.pass.targets->depth->name) {
			exchange(*pass.pass.targets->depth->name);
		}
	};

	std::set<std::string_view> names;
	const auto check_name = [&](const pipeline_pass_link& link, const std::string& pointer) {
		if (link.name.empty()) {
			out.problems.push_back(make_problem(scope, "pipeline/empty_pass_name", pointer + "/name",
				"pass must have a non-empty 'name'"));
		} else if (!names.insert(link.name).second) {
			out.problems.push_back(make_problem(scope, "pipeline/duplicate_pass_name", pointer + "/name",
				std::format("duplicate pass name '{}'", link.name)));
		}
	};
	for (std::size_t i = 0; i < pipeline.passes.size(); ++i) {
		const pipeline_pass_link& link = pipeline.passes[i];
		if (!link.repeat) {
			check_name(link, std::format("/passes/{}", i));
			continue;
		}
		if (link.group.empty()) {
			out.problems.push_back(make_problem(scope, "pipeline/invalid_repeat", std::format("/passes/{}/passes", i),
				"a repeat group holds at least one pass"));
		}
		for (std::size_t j = 0; j < link.group.size(); ++j) {
			if (!link.group[j].repeat) check_name(link.group[j], std::format("/passes/{}/passes/{}", i, j));
		}
	}

	for (std::size_t i = 0; i < pipeline.passes.size(); ++i) {
		const pipeline_pass_link& link = pipeline.passes[i];
		const std::string pointer = std::format("/passes/{}", i);
		if (!link.repeat) {
			add_pass(link, pointer, link.name);
			continue;
		}
		const pass_repeat_desc& repeat = *link.repeat;
		if (repeat.count < 1 || repeat.count > k_max_repeat_count) {
			out.problems.push_back(make_problem(scope, "pipeline/invalid_repeat", pointer + "/repeat/count",
				std::format("'count' is a number from 1 to {}", k_max_repeat_count)));
			continue;
		}
		if (const std::string why = swap_problem(pipeline, repeat.swap); !why.empty()) {
			out.problems.push_back(make_problem(scope, "pipeline/invalid_repeat", pointer + "/repeat/swap", why));
			continue;
		}
		std::set<std::string> writes;
		bool runs = false;
		for (std::uint32_t run = 0; run < repeat.count; ++run) {
			for (std::size_t j = 0; j < link.group.size(); ++j) {
				// A group inside a group is refused when the file is read.
				if (link.group[j].repeat) continue;
				add_pass(link.group[j], std::format("{}/passes/{}", pointer, j), std::format("{}#{}", link.group[j].name, run),
					run == 0 ? &writes : nullptr);
				runs = runs || out.passes.back().enabled;
			}
			// A group that is wholly off leaves the names: nobody wrote the other target.
			if (!runs || repeat.swap.empty()) continue;
			if (run == 0 && (!writes.contains(repeat.swap[1]) || writes.contains(repeat.swap[0]))) {
				out.problems.push_back(make_problem(scope, "pipeline/invalid_repeat", pointer + "/repeat/swap",
					std::format("a group with 'swap' writes '{}' and not '{}', which change names after each run; "
						"a group that ends in the target it started from needs no 'swap'", repeat.swap[1], repeat.swap[0])));
			}
			auto first = renamed.try_emplace(repeat.swap[0], repeat.swap[0]).first;
			auto second = renamed.try_emplace(repeat.swap[1], repeat.swap[1]).first;
			std::swap(first->second, second->second);
		}
	}

	validate(pipeline, out.passes, resolved, out.problems);
	for (compiled_pipeline_pass& pass : out.passes) {
		if (is_module_pass_type(pass.pass.primitive.value_or(std::string{}))) continue;
		for (auto& [param, value] : pass.pass.params) {
			const std::string name{ value.setting() };
			if (const auto declared = pipeline.settings.find(name); declared != pipeline.settings.end()) {
				value.json = bound_setting(name, declared->second);
			}
		}
	}
	// The runs of a repeated pass say the same thing of one place in the file.
	std::set<std::tuple<std::string, std::string, std::string>> told;
	std::erase_if(out.problems, [&told](const pipeline_problem& problem) {
		return !told.emplace(problem.code, problem.json_pointer, problem.message).second;
	});
	return out;
}

rnd::compiled_pipeline rnd::compile_pipeline(res::resource_system& resources, desc::desc_system& desc_system,
	const res::res_handle<pipeline_desc>& pipeline)
{
	const std::shared_ptr<pipeline_desc> loaded = pipeline.is_ready() && !pipeline.has_error() ? pipeline.get() : nullptr;
	if (!loaded) {
		compiled_pipeline out;
		out.source = res::refused_tag(pipeline);
		out.problems = pipeline_problems_of(pipeline);
		return out;
	}
	// Keeps every parent alive until the merge has copied it.
	std::vector<std::shared_ptr<pass_desc>> held;
	held.reserve(loaded->passes.size());
	return compile_pipeline(desc_system, *loaded, [&](const res::tag& parent, std::string& failure) -> const pass_desc* {
		auto handle = resources.require_sync<pass_desc>(resolve_pass_tag(resources, parent));
		std::shared_ptr<pass_desc> found = handle.is_ready() && !handle.has_error() ? handle.get() : nullptr;
		if (!found) {
			failure = std::format("failed to load '__parent' '{}': {}", parent.view(), handle.error_text());
			return nullptr;
		}
		held.push_back(std::move(found));
		return held.back().get();
	}, &setting_matches);
}

std::vector<rnd::pipeline_problem> rnd::module_pass_problems(const res::tag& pipeline, const compiled_pipeline_pass& pass,
	const pipeline_pass_registry& types)
{
	std::vector<pipeline_problem> out;
	const std::string primitive = pass.pass.primitive.value_or(std::string{});
	if (!pass.enabled || !is_module_pass_type(primitive)) {
		return out;
	}
	const pipeline_pass_type* type = types.find(primitive);
	if (!type) {
		out.push_back(make_problem(pipeline, "pipeline/unknown_primitive", pass.pointer + "/primitive",
			std::format("pass '{}' is left out: there is no pass type '{}'; a game module registers it, is the module loaded?",
				pass.link_name, primitive)));
		return out;
	}

	json::object params;
	for (const auto& [name, value] : pass.pass.params) {
		params[name] = value.json;
	}
	if (const desc::type_schema* schema = types.params_of(primitive)) {
		const desc::override_failure failure = desc::check_override_object(*schema, params);
		if (failure.status != desc::override_status::valid) {
			const std::string expected = desc::override_expectation(*schema, failure);
			out.push_back(make_problem(pipeline, "pipeline/invalid_param", pass.pointer + "/params" + failure.pointer,
				std::format("pass '{}' is left out: {}", pass.link_name, failure.status == desc::override_status::stale
					? std::format("'{}' is no param of '{}'", failure.pointer, primitive)
					: std::format("the value of '{}' does not fit{}{}", failure.pointer, expected.empty() ? "" : ": expected ", expected))));
			return out;
		}
	} else if (!params.empty()) {
		out.push_back(make_problem(pipeline, "pipeline/invalid_param", pass.pointer + "/params",
			std::format("pass '{}' is left out: the pass type '{}' takes no 'params'", pass.link_name, primitive)));
		return out;
	}

	json::object merged;
	pass.pass.serialize(merged);
	std::vector<std::string> refused;
	try {
		const pipeline_pass_registry::running_scope asking(types);
		type->validate(merged, refused);
	} catch (const std::exception& error) {
		refused.push_back(std::format("its type threw: {}", error.what()));
	} catch (...) {
		refused.emplace_back("its type threw");
	}
	for (const std::string& why : refused) {
		out.push_back(make_problem(pipeline, "pipeline/pass", pass.pointer, std::format("pass '{}' is left out: {}", pass.link_name, why)));
	}
	return out;
}

std::uint32_t rnd::views_of(const compiled_pipeline_pass& pass)
{
	if (!pass.enabled) {
		return 0u;
	}
	return view_combos(pass.when && pass.when->view ? *pass.when->view : pass_view_condition_desc{});
}

std::uint32_t rnd::view_of(const render_packet_t& packet)
{
	const pass_view_condition_desc view{
		.target_is_texture = !targets_backbuffer(packet.camera.color_targets),
		.editor_camera = packet.editor_camera,
		// Only the kinds of views a pipeline is checked for (view_combos).
		.has_overlays = !packet.editor_camera && !packet.overlays.empty(),
		.main_view = !packet.editor_camera && packet.main_view,
		.linear_output = packet.linear_output && !targets_backbuffer(packet.camera.color_targets),
	};
	std::uint32_t flags = 0;
	for (std::uint32_t i = 0; i < std::size(k_view_conditions); ++i) {
		flags |= *(view.*k_view_conditions[i].value) ? 1u << i : 0u;
	}
	return 1u << flags;
}

std::vector<rnd::pipeline_problem> rnd::leave_out_readers(const compiled_pipeline& pipeline, std::span<std::uint32_t> views)
{
	ASSERT_MSG(views.size() == pipeline.passes.size(), "leave_out_readers: one entry of views per pass");
	std::vector<pipeline_problem> out;
	// The views each target is written in so far, and the last pass left out that would have written it.
	std::map<std::string_view, std::uint32_t> written;
	std::map<std::string_view, const compiled_pipeline_pass*> lost;

	for (std::size_t i = 0; i < pipeline.passes.size(); ++i) {
		const compiled_pipeline_pass& pass = pipeline.passes[i];
		const std::uint32_t all = views_of(pass);
		if (all == 0u) {
			continue;
		}
		bool told = false;
		const auto read = [&](std::string_view target, std::string_view pointer, std::string_view what) {
			const auto writer = lost.find(target);
			const std::uint32_t missing = writer == lost.end() ? 0u : views[i] & ~written[target];
			if (missing == 0u) {
				return;
			}
			views[i] &= ~missing;
			if (std::exchange(told, true)) {
				return;
			}
			const auto in_file = pass.file_targets.find(target);
			const std::string_view where = missing == all ? "" : missing == (all & ~texture_view_combos()) ? " in the views of the window"
				: missing == (all & texture_view_combos()) ? " in the views into a texture" : " in some of its views";
			out.push_back(make_problem(pipeline.source, "pipeline/unwritten_target", pass.pointer + std::string{ pointer },
				std::format("pass '{}' is left out{}: it {} '{}', which the left out pass '{}' writes", pass.link_name, where, what,
					in_file != pass.file_targets.end() ? std::string_view{ in_file->second } : target, writer->second->link_name)));
		};
		if (pass.pass.inputs) {
			for (std::size_t m = 0; m < pass.pass.inputs->size(); ++m) {
				read((*pass.pass.inputs)[m].name, std::format("/inputs/{}/name", m), "reads");
			}
		}
		if (!pass.pass.targets) {
			continue;
		}
		const auto& color = pass.pass.targets->color;
		const auto& depth = pass.pass.targets->depth;
		if (color) {
			for (std::size_t m = 0; m < color->size(); ++m) {
				if ((*color)[m].load == pass_load_op::load) read((*color)[m].name, std::format("/targets/color/{}/name", m), "loads");
			}
		}
		if (depth && depth->name && depth->load.value_or(pass_load_op::load) == pass_load_op::load) {
			read(*depth->name, "/targets/depth/name", "loads");
		}

		const auto write = [&](std::string_view target) {
			// The view's own colour and depth are there whoever wrote them. A target bound to the camera is not: the runtime loads it only
			// after a pass of the same view wrote it.
			if (target.starts_with("view.")) return;
			written[target] |= views[i];
			if (views[i] != all) lost[target] = &pass;
		};
		if (color) {
			for (const pass_color_target_desc& target : *color) write(target.name);
		}
		if (depth && depth->name && writes_depth(pass.pass)) {
			write(*depth->name);
		}
	}
	return out;
}

std::optional<bool> rnd::setting_matches(const std::string& key, const boost::json::value& wanted)
{
	const cfg::variable_base* variable = cfg::find_variable(key);
	if (!variable) {
		return std::nullopt;
	}
	const auto is_text = [&wanted](std::string_view text) {
		return wanted.is_string() && text == std::string_view{ wanted.get_string() };
	};
	// The value is read as it is: a std::string made at every frame allocates in MSVC's debug runtime, however short.
	if (const auto* flag = dynamic_cast<const cfg::variable<bool>*>(variable)) {
		return wanted.is_bool() ? flag->value() == wanted.get_bool() : is_text(flag->value() ? "true" : "false");
	}
	if (const auto* integer = dynamic_cast<const cfg::variable<int>*>(variable); integer && wanted.is_number()) {
		return static_cast<double>(integer->value()) == wanted.to_number<double>();
	}
	if (const auto* real = dynamic_cast<const cfg::variable<float>*>(variable); real && wanted.is_number()) {
		return real->value() == static_cast<float>(wanted.to_number<double>());
	}
	if (const auto* text = dynamic_cast<const cfg::variable<std::string>*>(variable)) {
		return is_text(text->value());
	}
	return wanted.is_string() && is_text(variable->text());
}

std::vector<res::tag> rnd::find_parent_cycle(const res::tag& first,
	const std::function<std::optional<res::tag>(const res::tag&)>& parent_of)
{
	// Deeper chains than this are refused as a cycle would be: a guard against a resolver that never repeats a tag.
	constexpr std::size_t k_max_depth = 64;
	std::vector<res::tag> chain{ first };
	while (chain.size() <= k_max_depth) {
		const std::optional<res::tag> parent = parent_of(chain.back());
		if (!parent) {
			return {};
		}
		const bool seen = std::ranges::find(chain, *parent) != chain.end();
		chain.push_back(*parent);
		if (seen) {
			return chain;
		}
	}
	return chain;
}

std::string rnd::format_parent_chain(std::span<const res::tag> chain)
{
	std::string out;
	for (const res::tag& tag : chain) {
		if (!out.empty()) {
			out += " -> ";
		}
		out += tag.view();
	}
	return out;
}
