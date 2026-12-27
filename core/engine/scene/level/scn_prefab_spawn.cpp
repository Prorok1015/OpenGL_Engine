#include <snk/scene/level/scn_prefab_spawn.h>
#include "scn_hierarchy_destroy.h"
#include "scn_prefab_spawning.h"
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <snk/desc/desc_node_id.h>
#include <snk/resource/res_system.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/scn_ecs_assembler.h>
#include <snk/scene/scn_model.h>
#include <entt/entt.hpp>
#include <algorithm>
#include <filesystem>
#include <utility>

namespace {
	entt::entity find_world_root(entt::registry& world)
	{
		const auto roots = world.view<scn::world_root_component>();
		return roots.empty() ? entt::entity{ entt::null } : roots.front();
	}

	std::string name_of(const res::tag& tag)
	{
		std::string name = fs_paths::utf8_of(fs_paths::path_from_utf8(tag.relative()).filename());
		// "enemy.prefab.desc" is the node "enemy".
		if (const auto dot = name.find('.'); dot != std::string::npos && dot > 0) name.resize(dot);
		return name;
	}
}

void scn::detail::bind_world_root(entt::registry& world, const ecs_assembler& assembler, entt::entity root)
{
	world.emplace_or_replace<world_root_component>(root);
	world.ctx().insert_or_assign(prefab_spawning{ .assembler = &assembler, .world_root = root, .waited_for = {} });
}

bool scn::bind_prefab_spawning(entt::registry& world, const ecs_assembler& assembler)
{
	const entt::entity root = find_world_root(world);
	if (root == entt::null) return false;
	detail::bind_world_root(world, assembler, root);
	return true;
}

entt::entity scn::spawn_prefab(entt::registry& world, const res::tag& prefab, std::optional<eng::transform3d> local,
	entt::entity parent)
{
	auto* spawning = world.ctx().find<prefab_spawning>();
	if (!spawning || !spawning->assembler) {
		egLOG_WARN("scene", "spawn_prefab '{}': the world was not built from a desc, nothing to spawn with", prefab.view());
		return entt::null;
	}
	auto& resources = spawning->assembler->get_resource_system();
	auto handle = resources.require<prefab_desc>(prefab);
	if (!handle.is_ready() && !handle.has_error()) {
		if (spawning->waited_for.insert(std::string(prefab.view())).second) {
			egLOG_WARN("scene", "spawn_prefab '{}': not loaded yet, the frame waits for it; load it ahead and pass the handle",
				prefab.view());
		}
		handle = resources.require_sync<prefab_desc>(prefab);
	}
	return spawn_prefab(world, handle, local, parent);
}

entt::entity scn::spawn_prefab(entt::registry& world, const res::res_handle<prefab_desc>& prefab,
	std::optional<eng::transform3d> local, entt::entity parent)
{
	const auto* spawning = world.ctx().find<prefab_spawning>();
	if (!spawning || !spawning->assembler) {
		egLOG_WARN("scene", "spawn_prefab '{}': the world was not built from a desc, nothing to spawn with", prefab.get_tag().view());
		return entt::null;
	}
	if (parent == entt::null) parent = spawning->world_root;
	if (!world.valid(parent)) {
		egLOG_WARN("scene", "spawn_prefab '{}': the parent is gone", prefab.get_tag().view());
		return entt::null;
	}
	if (!prefab.is_ready()) {
		egLOG_WARN("scene", "spawn_prefab '{}': the prefab did not load", prefab.get_tag().view());
		return entt::null;
	}
	const auto desc = prefab.get_sync();
	if (!desc) return entt::null;

	node_index::get(world);
	std::vector<std::uint64_t> path;
	if (const auto* parent_id = world.try_get<node_id_component>(parent)) path = parent_id->path;
	path.push_back(desc::new_node_id());

	const entt::entity root = world.create();
	world.emplace<node_id_component>(root, std::move(path));
	world.emplace<parent_component>(root, parent);
	world.get_or_emplace<children_component>(parent).children.push_back(root);
	world.emplace<spawned_root_component>(root);
	assemble_prefab(*spawning->assembler, world, root, *desc, name_of(prefab.get_tag()), prefab.get_tag());
	// assemble_prefab gives an identity transform the prefab root's own, so the one asked for is set after it.
	if (local) {
		world.get_or_emplace<local_transform>(root).local = local->to_matrix();
		if (auto* moved = world.ctx().find<ecs::event<transform_updated>>()) moved->emit(root);
	}
	return root;
}

void scn::despawn(entt::registry& world, entt::entity root)
{
	if (!world.valid(root)) return;
	if (world.all_of<world_root_component>(root) || !world.all_of<parent_component>(root)) {
		egLOG_WARN("scene", "despawn: the world's root and entities without a parent are not removed this way");
		return;
	}
	auto& queue = world.ctx().emplace<despawn_queue>();
	if (std::ranges::find(queue.roots, root) == queue.roots.end()) queue.roots.push_back(root);
}

void scn::detail::flush_despawns(entt::registry& world)
{
	auto* queue = world.ctx().find<despawn_queue>();
	if (!queue || queue->roots.empty()) return;
	// Removing a tree may hold another queued root (a child of it): whatever is gone by its turn is skipped.
	const std::vector<entt::entity> roots = std::exchange(queue->roots, {});
	for (const entt::entity root : roots) {
		if (!world.valid(root)) continue;
		if (const auto* parent = world.try_get<parent_component>(root); parent && world.valid(parent->parent)) {
			if (auto* siblings = world.try_get<children_component>(parent->parent)) {
				std::erase(siblings->children, root);
			}
		}
		detail::destroy_hierarchy(world, root);
	}
}
