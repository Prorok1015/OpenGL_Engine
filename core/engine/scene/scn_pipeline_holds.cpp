#include "scn_pipeline_holds.h"
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/resource/res_system.h>
#include <snk/common/ds/ds_task_system.hpp>
#include <snk/common/engine_assert.h>
#include <entt/entity/registry.hpp>

namespace
{
	void hold_pipeline(entt::registry& reg, entt::entity entity)
	{
		if (auto* holds = reg.ctx().find<scn::pipeline_holds>()) {
			holds->hold(entity, reg.get<scn::camera_pipeline>(entity).pipeline);
		}
	}

	void release_pipeline(entt::registry& reg, entt::entity entity)
	{
		if (auto* holds = reg.ctx().find<scn::pipeline_holds>()) {
			holds->release(entity);
		}
	}
}

scn::pipeline_holds& scn::pipeline_holds::attach(entt::registry& reg, res::resource_system& resources)
{
	if (auto* holds = reg.ctx().find<pipeline_holds>()) {
		return *holds;
	}
	auto& holds = reg.ctx().emplace<pipeline_holds>(resources);
	reg.on_construct<camera_pipeline>().connect<&hold_pipeline>();
	reg.on_update<camera_pipeline>().connect<&hold_pipeline>();
	reg.on_destroy<camera_pipeline>().connect<&release_pipeline>();
	return holds;
}

void scn::pipeline_holds::hold(entt::entity entity, const res::tag& pipeline)
{
	ASSERT_MSG(!ds::task_system::on_worker(), "pipeline_holds: a camera_pipeline is made or changed on the main thread only");
	if (!pipeline.is_valid()) {
		release(entity);
		return;
	}
	const res::tag file = pipeline.protocol() == res::tag::engine ? m_resources->engine_file(pipeline.relative()) : pipeline;
	if (const auto* held = find(entity); held && held->get_tag() == file) {
		return;
	}
	// Waited for: a view must not show a fallback's frames while its pipeline loads. A desc and its passes are small.
	m_held.insert_or_assign(entity, m_resources->require_sync<rnd::pipeline_desc>(file));
}

const res::res_handle<rnd::pipeline_desc>* scn::pipeline_holds::find(entt::entity entity) const
{
	const auto found = m_held.find(entity);
	return found == m_held.end() ? nullptr : &found->second;
}
