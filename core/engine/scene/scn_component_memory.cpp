#include <snk/scene/scn_component_memory.h>
#include <snk/common/eng_memory_report.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_engine_component_list.h>
#include <snk/scene/scn_scene_layer.h>
#include <snk/scene/scn_schema_components.h>
#include <entt/entity/registry.hpp>
#include <algorithm>
#include <cstdint>
#include <format>
#include <optional>

namespace
{
	struct pools
	{
		std::uint64_t bytes = 0;
		std::uint64_t count = 0;
	};

	// A pool that deletes in place keeps a tombstone where one was removed, and size() counts it. No engine type does; a module's may.
	std::uint64_t live_count(const entt::sparse_set& pool)
	{
		if (pool.policy() != entt::deletion_policy::in_place) {
			return pool.size();
		}
		return static_cast<std::uint64_t>(std::count_if(pool.begin(), pool.end(), [](const entt::entity e) { return e != entt::tombstone; }));
	}

	template<class T>
	void add_pool(const entt::registry& reg, pools& to)
	{
		const auto* pool = reg.storage<T>();
		if (!pool) {
			return;
		}
		to.count += live_count(*pool);
		// An empty component has no pages: its pool is the list of its entities alone.
		if constexpr (entt::component_traits<T>::page_size != 0) {
			to.bytes += pool->capacity() * sizeof(T);
		}
	}

	template<class... T>
	pools engine_pools(const entt::registry& reg, scn::type_list<T...>)
	{
		pools out;
		(add_pool<T>(reg, out), ...);
		return out;
	}

	struct module_pools
	{
		pools typed;
		// Without a C++ type: each value has a size of its own.
		std::uint64_t untyped = 0;
	};

	void add_module_pools(const entt::registry& reg, const scn::component_catalog& engine, const scn::component_catalog& layer, module_pools& to)
	{
		layer.for_each([&](const scn::component_entry& entry) {
			if (entry.category == scn::component_category::ctx || engine.find(entry.id)) {
				return;
			}
			if (const auto* pool = reg.storage(entry.id)) {
				const std::uint64_t count = live_count(*pool);
				if (scn::is_schema_component(entry)) {
					to.untyped += count;
				} else {
					to.typed.count += count;
					// The places in use: a pool without its type does not tell how many it holds.
					to.typed.bytes += pool->size() * entry.object_size;
				}
			}
		});
	}
}

void scn::report_component_memory(context_manager& contexts, ds::memory_rows& rows)
{
	module_pools of_module;
	contexts.for_each_set([&](context_set& set) {
		set.for_each([&](world_context& world) {
			const entt::registry& reg = world.state();
			const pools engine = engine_pools(reg, engine_component_types{});
			if (engine.count > 0) {
				rows.cpu(std::format("components of {}/{}", set.name(), world.get_name()), engine.bytes, engine.count);
			}
			if (scene_layer* layer = set.layer()) {
				add_module_pools(reg, contexts.catalog(), layer->catalog(), of_module);
			}
		});
	});
	if (of_module.typed.count > 0) {
		rows.cpu("components of the game module", of_module.typed.bytes, of_module.typed.count);
	}
	if (of_module.untyped > 0) {
		rows.cpu("components of the game module without a C++ type", std::nullopt, of_module.untyped);
	}
}
