#include "rnd_pipeline_library.h"
#include <snk/common/logger/engine_log.h>
#include <snk/config/cfg_api.h>
#include <snk/desc/desc_system.h>
#include <snk/resource/res_system.h>
#include <utility>

res::tag rnd::default_pipeline_of(const std::string& configured, const std::string& manifest)
{
	const std::string& name = configured.empty() ? manifest : configured;
	if (name.empty()) {
		return res::tag{};
	}
	const res::tag tag{ name };
	if (tag.protocol() != res::tag::default_protocol()) {
		egLOG_WARN("render", "the default pipeline '{}' is not a res:// tag, the engine's draws", name);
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
	for (const auto& [tag, pipeline] : m_entries) {
		m_resources.unwatch(tag, this);
	}
}

rnd::pipeline_runtime* rnd::pipeline_library::find(const res::tag& tag)
{
	auto found = m_entries.find(tag);
	if (found == m_entries.end()) {
		found = m_entries.try_emplace(tag).first;
		found->second.handle = m_resources.require<pipeline_desc>(tag);
		// keep_dependencies: a pass file that changes reaches a pipeline whose load failed too.
		m_resources.watch(tag, this, [this, tag](const res::tag&) { on_changed(tag); }, true);
		build(found->second);
	}
	found->second.asked_at = m_frame;
	return found->second.runtime.get();
}

void rnd::pipeline_library::on_changed(const res::tag& tag)
{
	const auto found = m_entries.find(tag);
	if (found == m_entries.end()) {
		return;
	}
	found->second.handle = m_resources.require<pipeline_desc>(tag);
	found->second.pending = true;
}

void rnd::pipeline_library::rebuild(const res::tag& tag)
{
	if (const auto found = m_entries.find(tag); found != m_entries.end()) {
		found->second.pending = true;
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
		m_resources.unwatch(it->first, this);
		it = m_entries.erase(it);
		++m_generation;
	}
	for (auto& [tag, pipeline] : m_entries) {
		for (const auto& [key, value] : pipeline.settings) {
			pipeline.pending = pipeline.pending || cfg::config_view{}.value(key) != value;
		}
		if (pipeline.pending) {
			build(pipeline);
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
	pipeline.problems = compiled.problems;
	if (pipeline.problems.empty()) {
		if (m_prepare) {
			m_prepare(compiled);
		}
		auto runtime = std::make_unique<pipeline_runtime>(std::move(compiled), m_registry, m_stream);
		if (runtime->ok()) {
			pipeline.runtime = std::move(runtime);
			return;
		}
		for (const std::string& text : runtime->problems()) {
			pipeline_problem& problem = pipeline.problems.emplace_back();
			problem.scope = pipeline.handle.get_tag();
			problem.code = "pipeline/pass";
			problem.message = text;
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
