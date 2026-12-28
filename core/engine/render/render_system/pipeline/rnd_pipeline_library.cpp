#include "rnd_pipeline_library.h"
#include "rnd_pipeline_desc_adapter.h"
#include <snk/common/logger/engine_log.h>
#include <snk/desc/desc_system.h>
#include <snk/resource/res_system.h>
#include <algorithm>
#include <utility>

res::tag rnd::default_pipeline_of(const std::string& configured, const std::string& manifest)
{
	const std::string& name = configured.empty() ? manifest : configured;
	if (name.empty()) {
		return res::tag{};
	}
	const res::tag tag{ name };
	if (tag.protocol() != res::tag::default_protocol() && tag.protocol() != res::tag::engine) {
		egLOG_WARN("render", "the default pipeline '{}' is not a res:// or engine:// tag, the engine's draws", name);
		return res::tag{};
	}
	return tag;
}

rnd::pipeline_library::pipeline_library(res::resource_system& resources, desc::desc_system& descs,
	const pipeline_pass_registry& registry, const frame_stream_buffer& stream, std::function<void(const compiled_pipeline&)> prepare)
	: m_resources(resources)
	, m_descs(descs)
	, m_registry(registry)
	, m_stream(stream)
	, m_prepare(std::move(prepare))
{
}

rnd::pipeline_library::~pipeline_library()
{
	for (auto& [tag, pipeline] : m_entries) {
		unwatch(tag, pipeline);
	}
}

rnd::pipeline_runtime* rnd::pipeline_library::find(const res::tag& tag)
{
	auto found = m_entries.find(tag);
	if (found == m_entries.end()) {
		found = m_entries.try_emplace(tag).first;
		const res::tag file = resolve_pass_tag(m_resources, tag);
		found->second.handle = m_resources.require<pipeline_desc>(file);
		// keep_dependencies: a pass file that changes reaches a pipeline whose load failed too.
		m_resources.watch(file, &found->second, [this, tag](const res::tag&) { on_changed(tag); }, true);
		build(found->second);
	}
	found->second.asked_at = m_frame;
	return found->second.runtime.get();
}

const rnd::pipeline_runtime* rnd::pipeline_library::built(const res::tag& tag) const
{
	const auto found = m_entries.find(tag);
	return found == m_entries.end() ? nullptr : found->second.runtime.get();
}

void rnd::pipeline_library::on_changed(const res::tag& tag)
{
	const auto found = m_entries.find(tag);
	if (found == m_entries.end()) {
		return;
	}
	found->second.handle = m_resources.require<pipeline_desc>(resolve_pass_tag(m_resources, tag));
	found->second.pending = true;
}

void rnd::pipeline_library::drop(const res::tag& tag)
{
	if (const auto found = m_entries.find(tag); found != m_entries.end()) {
		unwatch(found->first, found->second);
		m_entries.erase(found);
		++m_generation;
	}
}

bool rnd::pipeline_library::pending(const res::tag& tag) const
{
	const auto found = m_entries.find(tag);
	return found != m_entries.end() && found->second.pending;
}

void rnd::pipeline_library::rebuild(const res::tag& tag)
{
	if (const auto found = m_entries.find(tag); found != m_entries.end()) {
		found->second.pending = true;
	}
}

bool rnd::pipeline_library::can_be_completed(const entry& pipeline) const
{
	return pipeline.runtime && std::ranges::any_of(pipeline.runtime->missing_types(),
		[this](const std::string& type) { return m_registry.find(type) != nullptr; });
}

void rnd::pipeline_library::drop_type(std::string_view type)
{
	for (auto& [tag, pipeline] : m_entries) {
		if (pipeline.runtime && pipeline.runtime->drop_passes(type)) {
			pipeline.pending = true;
		}
	}
}

void rnd::pipeline_library::for_each_runtime(const std::function<void(const res::tag&, pipeline_runtime&)>& visit)
{
	for (auto& [tag, pipeline] : m_entries) {
		if (pipeline.runtime) {
			visit(tag, *pipeline.runtime);
		}
	}
}

void rnd::pipeline_library::update()
{
	++m_frame;
	for (auto it = m_entries.begin(); it != m_entries.end();) {
		if (it->first == m_kept || m_frame - it->second.asked_at <= k_unused_frames) {
			++it;
			continue;
		}
		unwatch(it->first, it->second);
		it = m_entries.erase(it);
		++m_generation;
	}
	const bool types_changed = m_types_seen != m_registry.generation();
	m_types_seen = m_registry.generation();
	for (auto& [tag, pipeline] : m_entries) {
		pipeline.pending = pipeline.pending || (types_changed && can_be_completed(pipeline));
		for (const setting_condition& condition : pipeline.settings) {
			pipeline.pending = pipeline.pending || setting_matches(condition.key, condition.wanted) != condition.matched;
		}
		pipeline.pending = pipeline.pending || std::ranges::any_of(pipeline.numbers, &switches_passes);
		if (pipeline.pending) {
			build(pipeline);
		}
	}
}

void rnd::pipeline_library::unwatch(const res::tag& tag, entry& pipeline)
{
	m_resources.unwatch(resolve_pass_tag(m_resources, tag), &pipeline);
	for (const res::tag& file : pipeline.overrides) {
		m_resources.unwatch(file, &pipeline);
	}
}

void rnd::pipeline_library::watch_overrides(entry& pipeline, const compiled_pipeline& compiled)
{
	for (const res::tag& file : pipeline.overrides) {
		m_resources.unwatch(file, &pipeline);
	}
	pipeline.overrides.clear();
	for (const compiled_pipeline_pass& pass : compiled.passes) {
		if (!pass.pass.shader || !pass.pass.shader->shader_override) {
			continue;
		}
		const res::tag file = resolve_pass_tag(m_resources, *pass.pass.shader->shader_override);
		if (std::ranges::find(pipeline.overrides, file) == pipeline.overrides.end()) {
			pipeline.overrides.push_back(file);
			// An entry keeps its address while it is in the map.
			m_resources.watch(file, &pipeline, [&pipeline](const res::tag&) { pipeline.pending = true; });
		}
	}
}

void rnd::pipeline_library::build(entry& pipeline)
{
	if (!pipeline.handle.is_ready() && !pipeline.handle.has_error()) {
		return;
	}
	pipeline.pending = false;
	++m_generation;

	compiled_pipeline compiled = compile_pipeline(m_resources, m_descs, pipeline.handle);
	pipeline.settings = compiled.settings;
	pipeline.numbers = compiled.numbers;
	watch_overrides(pipeline, compiled);
	pipeline.problems = compiled.problems;
	bool built = false;
	if (pipeline.problems.empty()) {
		if (m_prepare) {
			m_prepare(compiled);
		}
		auto runtime = std::make_unique<pipeline_runtime>(std::move(compiled), m_registry, m_stream);
		if (runtime->ok()) {
			pipeline.problems = runtime->left_out();
			pipeline.runtime = std::move(runtime);
			built = true;
		} else {
			for (const std::string& text : runtime->problems()) {
				pipeline_problem& problem = pipeline.problems.emplace_back();
				problem.scope = pipeline.handle.get_tag();
				problem.code = "pipeline/pass";
				problem.message = text;
			}
		}
	}
	// The file is broken and a module is back: the last good pipeline gets its passes again.
	if (!built && can_be_completed(pipeline)) {
		auto last_good = std::make_unique<pipeline_runtime>(pipeline.runtime->pipeline(), m_registry, m_stream);
		if (last_good->ok()) {
			pipeline.runtime = std::move(last_good);
		}
	}
	for (const pipeline_problem& problem : pipeline.problems) {
		egLOG_ERROR("render", "pipeline {} {}: {}", pipeline.handle.get_tag().view(), problem.json_pointer, problem.message);
	}
}

const std::vector<rnd::pipeline_problem>& rnd::pipeline_library::problems(const res::tag& tag) const
{
	static const std::vector<pipeline_problem> none;
	const auto found = m_entries.find(tag);
	return found == m_entries.end() ? none : found->second.problems;
}

void rnd::pipeline_library::for_each(
	const std::function<void(const res::tag&, const std::vector<pipeline_problem>&, const pipeline_runtime*)>& visit) const
{
	for (const auto& [tag, pipeline] : m_entries) {
		visit(tag, pipeline.problems, pipeline.runtime.get());
	}
}
