#pragma once
#include <snk/scene/level/scn_embedded_world.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/resource/resources/res_resource_handle.hpp>
#include <entt/entity/registry.hpp>
#include <cstdint>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ecs { class system_factory; }
namespace res { class resource_system; }

// The embedded worlds of one set (#1630): what the hooks asked for and what the set made. Not part of the engine's API.
namespace scn
{
	class ecs_assembler;

	namespace detail
	{
		// The entity that asks for a world, by its registry: a world rebuilt in place (a reload) gives the same source back.
		struct embedded_source
		{
			const entt::registry* registry = nullptr;
			entt::entity entity = entt::null;

			bool operator==(const embedded_source&) const = default;
			auto operator<=>(const embedded_source&) const = default;
		};

		struct embedded_live
		{
			embedded_source source;
			embedded_world params;
			// The contents from the outermost embedded world down to this one: a cycle repeats one of them.
			std::vector<res::tag> chain;
			// Its source went this frame: kept until the frame's creations, one of which may take it back (reclaim).
			bool leaving = false;
		};

		struct embedded_pending
		{
			embedded_source source;
			res::res_handle<prefab_desc> content;
		};

		struct embedded_worlds
		{
			std::vector<std::pair<embedded_source, bool>> requests;
			// By the world's name.
			std::unordered_map<std::string, embedded_live> live;
			// Sources whose content still loads.
			std::vector<embedded_pending> pending;
			std::map<embedded_source, embedded_world_problem> problems;
			std::vector<embedded_world_problem> problem_rows;
			std::uint64_t generation = 0;
			// The set clears its worlds: the hooks of the registries going ask for nothing.
			bool closing = false;
			// The base's services, for a set without a layer (context_manager::make_set).
			ecs::system_factory* base_systems = nullptr;
			ecs_assembler* base_assembler = nullptr;
			res::resource_system* base_resources = nullptr;
			bool no_services_said = false;
		};

		// Connects the hooks of embedded_world in a world of the set.
		void attach_embedded_hooks(entt::registry& world);
	}
}
