#include "edt_pipeline_check.h"
#include <snk/desc/desc_system.h>
#include <snk/resource/res_system.h>
#include <algorithm>
#include <cstdint>
#include <format>
#include <set>
#include <utility>

namespace
{
	std::string_view queue_name(rnd::pass_filter_queue queue)
	{
		switch (queue) {
		case rnd::pass_filter_queue::opaque: return "opaque";
		case rnd::pass_filter_queue::transparent: return "transparent";
		case rnd::pass_filter_queue::all: return "all";
		case rnd::pass_filter_queue::sky: return "sky";
		case rnd::pass_filter_queue::shadow: return "shadow";
		case rnd::pass_filter_queue::additive: return "additive";
		}
		return {};
	}

	std::string_view load_name(rnd::pass_load_op load)
	{
		switch (load) {
		case rnd::pass_load_op::load: return "load";
		case rnd::pass_load_op::clear: return "clear";
		case rnd::pass_load_op::camera: return "camera";
		}
		return {};
	}

	// What the renderer would draw without, for a pipeline compiled with the project's settings as it does: a pass they turn off is
	// not left out.
	void add_left_out(const rnd::compiled_pipeline& pipeline, const rnd::pipeline_pass_registry& types, std::vector<rnd::pipeline_problem>& problems)
	{
		const auto add = [&problems](std::vector<rnd::pipeline_problem> found) {
			for (rnd::pipeline_problem& problem : found) {
				// The runs of a repeated pass are one place of the file.
				if (std::ranges::find(problems, problem) == problems.end()) problems.push_back(std::move(problem));
			}
		};
		std::vector<std::uint32_t> views;
		views.reserve(pipeline.passes.size());
		for (const rnd::compiled_pipeline_pass& pass : pipeline.passes) {
			std::vector<rnd::pipeline_problem> found = rnd::module_pass_problems(pipeline.source, pass, types);
			views.push_back(found.empty() ? rnd::views_of(pass) : 0u);
			add(std::move(found));
		}
		if (pipeline.ok()) add(rnd::leave_out_readers(pipeline, views));
	}
}

std::string edt::merged_pass_text(const rnd::pass_desc& pass)
{
	std::string text = pass.primitive.value_or("(no primitive)");
	if (pass.filter && pass.filter->queue) {
		text += std::format(" {}", queue_name(*pass.filter->queue));
	}
	if (pass.targets) {
		std::string names;
		if (pass.targets->color) {
			for (const rnd::pass_color_target_desc& color : *pass.targets->color) {
				names += std::format("{}{} ({})", names.empty() ? "" : ", ", color.name, load_name(color.load));
			}
		}
		if (pass.targets->depth && pass.targets->depth->name) {
			names += std::format("{}{}", names.empty() ? "" : ", ", *pass.targets->depth->name);
		}
		if (!names.empty()) text += " -> " + names;
	}
	return text;
}

edt::pipeline_check edt::check_pipeline_value(desc::desc_system& descs, const res::tag& scope, const boost::json::object& value,
	const rnd::pass_lookup_fn& pass_of, const rnd::pipeline_pass_registry* types)
{
	pipeline_check out;
	out.problems = rnd::check_pipeline_json(descs, scope, value);
	if (!out.problems.empty()) {
		return out;
	}
	auto pipeline = std::dynamic_pointer_cast<rnd::pipeline_desc>(descs.create_instance(rnd::pipeline_desc::__type, scope));
	if (!pipeline) {
		return out;
	}
	pipeline->deserialize(descs, value);
	const rnd::compiled_pipeline compiled = rnd::compile_pipeline(descs, *pipeline, pass_of);
	out.problems = compiled.problems;
	if (types) {
		add_left_out(rnd::compile_pipeline(descs, *pipeline, pass_of, &rnd::setting_matches), *types, out.problems);
	}
	out.merged.reserve(pipeline->passes.size());
	for (std::size_t i = 0; i < pipeline->passes.size(); ++i) {
		const rnd::pipeline_pass_link& link = pipeline->passes[i];
		if (link.repeat) {
			out.merged.push_back(std::format("repeat x{}{}{}", link.repeat->count,
				link.repeat->swap.size() == 2 ? ", swap " : "",
				link.repeat->swap.size() == 2 ? link.repeat->swap[0] + " and " + link.repeat->swap[1] : std::string{}));
			continue;
		}
		const std::string pointer = std::format("/passes/{}", i);
		const auto found = std::ranges::find(compiled.passes, pointer, &rnd::compiled_pipeline_pass::pointer);
		if (found == compiled.passes.end() || !found->pass.primitive) {
			out.merged.emplace_back();
			continue;
		}
		// A pass after a repeat group is shown with the targets its file names.
		rnd::pass_desc shown = found->pass;
		const auto in_file = [&found](std::string& target) {
			if (const auto name = found->file_targets.find(target); name != found->file_targets.end()) target = name->second;
		};
		if (shown.inputs) {
			for (rnd::pass_input_desc& input : *shown.inputs) in_file(input.name);
		}
		if (shown.targets && shown.targets->color) {
			for (rnd::pass_color_target_desc& color : *shown.targets->color) in_file(color.name);
		}
		if (shown.targets && shown.targets->depth && shown.targets->depth->name) in_file(*shown.targets->depth->name);
		out.merged.push_back(merged_pass_text(shown));
	}
	return out;
}

edt::pipeline_check edt::pipeline_checker::check(res::resource_system& resources, desc::desc_system& descs, const res::tag& scope,
	const boost::json::object& value, const rnd::pipeline_pass_registry* types)
{
	std::set<std::string> asked;
	bool pending = false;
	const auto request = [&](const res::tag& tag) {
		const std::string key(tag.view());
		asked.insert(key);
		const auto it = m_passes.insert_or_assign(key, resources.require<rnd::pass_desc>(tag)).first;
		pending = pending || (!it->second.is_ready() && !it->second.has_error());
	};
	const auto request_parents = [&request](const auto& self, const boost::json::value* passes) -> void {
		if (!passes || !passes->is_array()) return;
		for (const boost::json::value& link : passes->get_array()) {
			if (!link.is_object()) continue;
			const boost::json::value* parent = link.get_object().if_contains("__parent");
			if (parent && parent->is_string() && !parent->get_string().empty()) request(res::tag{ std::string(parent->get_string()) });
			if (link.get_object().contains("repeat")) self(self, link.get_object().if_contains("passes"));
		}
	};
	request_parents(request_parents, value.if_contains("passes"));
	std::erase_if(m_passes, [&asked](const auto& item) { return !asked.contains(item.first); });
	if (pending) {
		pipeline_check out;
		out.pending = true;
		out.problems = rnd::check_pipeline_json(descs, scope, value);
		return out;
	}
	return check_pipeline_value(descs, scope, value, [this](const res::tag& parent, std::string& failure) -> const rnd::pass_desc* {
		const auto it = m_passes.find(std::string(parent.view()));
		if (it == m_passes.end() || !it->second.is_ready() || it->second.has_error()) {
			// Why the pass did not load (a cycle of its own parents, a missing parent, a refused field) is the load's text.
			const std::string why = it == m_passes.end() ? std::string{} : it->second.error_text();
			failure = why.empty() ? std::format("failed to load '__parent' '{}'", parent.view())
				: std::format("failed to load '__parent' '{}': {}", parent.view(), why);
			return nullptr;
		}
		return it->second.get().get();
	}, types);
}
