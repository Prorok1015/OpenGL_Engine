#pragma once
#include <snk/scene/level/scn_embedded_world.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/resource/resources/res_resource_handle.hpp>
#include <entt/entity/registry.hpp>
#include <cstdint>
#include <map>
#include <functional>
#include <string>
#include <string_view>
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
		// Put in the ctx of every world of the set by create_context: a world made again (a reload, a destroy and a create
		// at the same address) has another token, so a source of the old one is not found in it.
		struct embedded_world_token
		{
			std::uint64_t value = 0;
		};

		// The entity that asks for a world, by the token of its world.
		struct embedded_source
		{
			std::uint64_t world = 0;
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

		struct name_hash
		{
			using is_transparent = void;
			std::size_t operator()(std::string_view name) const noexcept { return std::hash<std::string_view>{}(name); }
		};

		struct embedded_worlds
		{
			std::vector<std::pair<embedded_source, bool>> requests;
			// By the world's name.
			std::unordered_map<std::string, embedded_live, name_hash, std::equal_to<>> live;
			// Sources whose content still loads.
			std::vector<embedded_pending> pending;
			std::map<embedded_source, embedded_world_problem> problems;
			std::vector<embedded_world_problem> problem_rows;
			std::uint64_t generation = 0;
			std::uint64_t rows_generation = 0;
			std::uint64_t next_world_token = 1;
			// A world went, or a content that did not load changed: the sources with a row are asked for again at the next
			// boundary.
			bool retry_problems = false;
			// The content each source failed to load, and the watch on it (#1687): a fixed or added file asks them again.
			std::map<embedded_source, res::tag> failed_content;
			std::unordered_map<res::tag, res::resource_system*> load_watches;
			// The set clears its worlds: the hooks of the registries going ask for nothing.
			bool closing = false;
			// The base's services, for a set without a layer (context_manager::make_set).
			ecs::system_factory* base_systems = nullptr;
			ecs_assembler* base_assembler = nullptr;
			res::resource_system* base_resources = nullptr;
		};

		// Ends every watch on a content that did not load.
		void drop_load_watches(embedded_worlds& state);

		// Connects the hooks of embedded_world in a world of the set and gives the world its token.
		void attach_embedded_hooks(entt::registry& world, std::uint64_t token);
	}
}
