#include <snk/scene/scn_transform_system.h>
#include <snk/common/common.h>
#include <snk/scene/scn_camera_pipeline.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_spatial.h>
#include <snk/ecs/ecs_event.hpp>
#include <snk/common/logger/engine_log.h>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <unordered_set>
#include <vector>

namespace {

    // Game code can destroy entities with a bare reg.destroy at any phase: they may still be queued in
    // transform_updated / hierarchy_updated, and their parent may still list them (#543). phase::transform is
    // the only consumer, so it skips them; a dead child is also dropped from its parent's list here.
    void drop_dead_children(entt::registry& registry, scn::children_component& kids)
    {
        std::erase_if(kids.children, [&](entt::entity child) { return !registry.valid(child); });
    }

    void topological_sort(entt::entity ent,
                          std::vector<entt::entity>& sorted,
                          std::unordered_set<entt::entity>& visited,
                          entt::registry& registry,
                          entt::view<entt::get_t<scn::children_component>>& children)
    {
        if (!registry.valid(ent)) return;
        if (visited.contains(ent)) return;
        visited.insert(ent);

        sorted.push_back(ent);

        if (!children.contains(ent)) return;

        auto&& kids = children.get<0>(ent);
        drop_dead_children(registry, kids);
        for (auto&& child : kids.children) {
            topological_sort(child, sorted, visited, registry, children);
        }
    }

    void update_depth_system(entt::registry& registry,
                             ecs::event<scn::hierarchy_updated>& event,
                             entt::view<entt::get_t<scn::depth_level>> depths,
                             entt::view<entt::get_t<const scn::parent_component>> parents,
                             entt::view<entt::get_t<scn::children_component>> children)
    {
        std::unordered_set<entt::entity> visited;
        std::vector<entt::entity> sorted;

        for (auto&& ent : event) {
            topological_sort(ent, sorted, visited, registry, children);
        }

        for (auto&& ent : sorted) {
            std::uint32_t depth = 0;
            if (parents.contains(ent)) {
                auto&& parent = parents.get<0>(ent);
                if (depths.contains(parent.parent)) {
                    depth = depths.get<0>(parent.parent).value + 1;
                }
            }
			if (depths.contains(ent)) {
                depths.get<0>(ent).value = depth;
            } else {
                depths.storage()->emplace<scn::depth_level>(ent, { depth });
            }
        }

        event.clear();
    }

    // Kept in the world's ctx for its memory alone: every frame starts it afresh.
    struct transform_scratch
    {
        struct mark
        {
            entt::entity entity = entt::null;
            std::uint32_t frame = 0;
        };

        // By the index of an entity: who was recomputed there last, and in which frame.
        std::vector<mark> marks;
        std::uint32_t frame = 0;
        std::vector<entt::entity> ordered;
        std::vector<std::uint32_t> depths;
        std::vector<std::size_t> starts;
        std::vector<entt::entity> moved;

        void begin_frame()
        {
            if (++frame == 0) {
                marks.clear();
                frame = 1;
            }
            moved.clear();
        }

        bool recomputed(entt::entity ent) const
        {
            const std::size_t index = entt::to_entity(ent);
            return index < marks.size() && marks[index].entity == ent && marks[index].frame == frame;
        }

        void note_recomputed(entt::entity ent)
        {
            const std::size_t index = entt::to_entity(ent);
            if (index >= marks.size()) {
                marks.resize(std::max(index + 1, marks.size() * 2));
            }
            marks[index] = { ent, frame };
            moved.push_back(ent);
        }
    };

    // Fills scratch.ordered with the entities of the event, the shallow ones first.
    template<class DepthOf>
    void order_from_shallow(const ecs::event<scn::transform_updated>& event, transform_scratch& scratch, DepthOf&& depth_of)
    {
        const std::vector<entt::entity>& list = event.list();
        scratch.ordered.assign(list.begin(), list.end());
        if (list.size() < 2) {
            return;
        }
        scratch.depths.clear();
        std::size_t deepest = 0;
        for (const entt::entity ent : list) {
            scratch.depths.push_back(depth_of(ent));
            deepest = std::max<std::size_t>(deepest, scratch.depths.back());
        }
        // A stale or broken depth_level must not decide how much memory is taken.
        constexpr std::size_t spare_depths = 64;
        if (deepest > list.size() + spare_depths) {
            std::sort(scratch.ordered.begin(), scratch.ordered.end(), [&](entt::entity a, entt::entity b) { return depth_of(a) < depth_of(b); });
            return;
        }
        scratch.starts.assign(deepest + 2, 0);
        for (const std::uint32_t depth : scratch.depths) {
            ++scratch.starts[std::size_t{ depth } + 1];
        }
        for (std::size_t depth = 1; depth < scratch.starts.size(); ++depth) {
            scratch.starts[depth] += scratch.starts[depth - 1];
        }
        for (std::size_t i = 0; i < list.size(); ++i) {
            scratch.ordered[scratch.starts[scratch.depths[i]]++] = list[i];
        }
    }

    // Goes down to every child, a recomputed one too: with a wrong depth_level a child may have come before its parent.
    void update_world_matrix_recursive(entt::entity ent,
                                       entt::registry& registry,
                                       entt::view<entt::get_t<scn::local_transform, scn::world_transform>>& view,
                                       entt::view<entt::get_t<const scn::parent_component>>& parents,
                                       entt::view<entt::get_t<scn::children_component>>& children_list,
                                       transform_scratch& scratch)
    {
        glm::mat4 parent_world{ 1.0 };
        if (parents.contains(ent)) {
            auto& parent = parents.get<0>(ent);
            if (view.contains(parent.parent)) {
                parent_world = view.get<1>(parent.parent).world;
            }
        }

        auto&& [local, world] = view.get(ent);
        world.world = parent_world * local.local;
        scratch.note_recomputed(ent);

        if (children_list.contains(ent)) {
            auto& kids = children_list.get<0>(ent);
            drop_dead_children(registry, kids);
            for (auto&& child : kids.children) {
                if (view.contains(child)) {
                    update_world_matrix_recursive(child, registry, view, parents, children_list, scratch);
                }
            }
        }
    }

    void update_transform_system(entt::registry& registry,
                                 ecs::event<scn::transform_updated>& event,
                                 entt::view<entt::get_t<scn::local_transform, scn::world_transform>> view,
                                 entt::view<entt::get_t<const scn::depth_level>> depth,
                                 entt::view<entt::get_t<const scn::parent_component>> parents,
                                 entt::view<entt::get_t<scn::children_component>> children)
    {
        // contains() is false for a destroyed entity and for one without local/world_transform.
        event.erase_if([&](entt::entity ent) { return !view.contains(ent); });

        const auto depth_of = [&](entt::entity ent) { return depth.contains(ent) ? depth.get<0>(ent).value : 0u; };
        auto& scratch = registry.ctx().emplace<transform_scratch>();
        scratch.begin_frame();
        order_from_shallow(event, scratch, depth_of);
        for (const entt::entity ent : scratch.ordered) {
            // An ancestor that moved took it along.
            if (!scratch.recomputed(ent)) {
                update_world_matrix_recursive(ent, registry, view, parents, children, scratch);
            }
        }
        if (auto* spatial = scn::spatial_world::find(registry); spatial && !scratch.moved.empty()) {
            spatial->entities_moved(registry, scratch.moved);
        }
        if (!scratch.moved.empty()) {
            scn::request_redraw(registry);
        }

        event.clear();
    }
}

void scn::init_transform_system(ecs::system_factory& factory)
{
    factory.register_system<update_depth_system>("scn::depth_system",
        { .phase = ecs::phase::transform, .run_in_edit = true });
    factory.register_system<update_transform_system>("scn::transform_system",
        { .phase = ecs::phase::transform, .after = { "scn::depth_system" }, .run_in_edit = true });
}
