#pragma once
#include <snk/render/rnd_pipeline_desc.h>
#include <snk/resource/resources/res_resource_handle.hpp>
#include <snk/common/snk_api.h>
#include <entt/entity/entity.hpp>
#include <entt/fwd.hpp>
#include <cstddef>
#include <unordered_map>

namespace res { class resource_system; }

namespace scn
{
	// The pipeline desc each camera_pipeline names, asked for as the component is made: a level or prefab load then
	// waits for it like any other resource, and the view's first frame has it (#1622). A registry ctx only the engine makes.
	class SNK_API pipeline_holds
	{
	public:
		// Made on first use; the resources are fixed by the first call.
		static pipeline_holds& attach(entt::registry& reg, res::resource_system& resources);

		explicit pipeline_holds(res::resource_system& resources) : m_resources(&resources) {}
		pipeline_holds(pipeline_holds&&) = default;
		pipeline_holds& operator=(pipeline_holds&&) = default;
		pipeline_holds(const pipeline_holds&) = delete;
		pipeline_holds& operator=(const pipeline_holds&) = delete;

		void hold(entt::entity entity, const res::tag& pipeline);
		void release(entt::entity entity) { m_held.erase(entity); }
		const res::res_handle<rnd::pipeline_desc>* find(entt::entity entity) const;
		std::size_t size() const { return m_held.size(); }

	private:
		res::resource_system* m_resources;
		std::unordered_map<entt::entity, res::res_handle<rnd::pipeline_desc>> m_held;
	};
}
