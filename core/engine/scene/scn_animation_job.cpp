#include <snk/scene/scn_animation_job.h>
#include <snk/scene/scn_model.h>
#include <snk/common/mem_allocator.h>
#include <memory_resource>
#include <optional>
#include <vector>

namespace
{
    // The skeleton roots of one pass over the bones: a climb ends at the first bone whose root is known, so a skeleton costs
    // one step per bone, not one per level. Kept for the pass only: a bone may hang elsewhere by the next frame.
    class skeleton_roots
    {
    public:
        explicit skeleton_roots(entt::registry& reg)
            : m_reg(reg), m_bones(reg.storage<scn::bone_component>()),
              m_roots(m_bones.size(), entt::entity{ entt::null }, ds::frame_allocator())
        {
        }

        entt::entity of(entt::entity bone)
        {
            entt::entity root = bone;
            while (const auto above = parent_in_skeleton(root)) {
                root = *above;
                if (const entt::entity known = known_root(root); known != entt::null) {
                    root = known;
                    break;
                }
            }
            for (entt::entity node = bone; node != root && remember(node, root);) {
                const auto above = parent_in_skeleton(node);
                if (!above) break;
                node = *above;
            }
            return root;
        }

    private:
        std::optional<entt::entity> parent_in_skeleton(entt::entity node) const
        {
            const auto* parent = m_reg.try_get<scn::parent_component>(node);
            if (!parent || m_reg.all_of<scn::scene_anchor_component>(parent->parent)) return std::nullopt;
            return parent->parent;
        }

        entt::entity known_root(entt::entity node) const
        {
            return m_bones.contains(node) ? m_roots[m_bones.index(node)] : entt::entity{ entt::null };
        }

        // False: the root was known, and so it is for every bone above.
        bool remember(entt::entity node, entt::entity root)
        {
            if (!m_bones.contains(node)) return true;
            entt::entity& known = m_roots[m_bones.index(node)];
            if (known != entt::null) return false;
            known = root;
            return true;
        }

        entt::registry& m_reg;
        const entt::storage_for_t<scn::bone_component>& m_bones;
        std::pmr::vector<entt::entity> m_roots;
    };
}

void update_bone_offsets_system(
    entt::registry& reg,
    entt::view<entt::get_t<const scn::bone_component, const scn::world_transform>> bones_view
)
{
    skeleton_roots roots(reg);
    for (auto&& [ent, bone, transform] : bones_view.each()) {
        const entt::entity skeleton_root = roots.of(ent);
        if (auto* matrices_comp = reg.try_get<scn::bone_matrices_component>(skeleton_root)) {
            if (bone.index >= 0 && bone.index < (int)matrices_comp->matrices.size()) {
                matrices_comp->matrices[bone.index] = transform.world * bone.offset;
            }
        }
    }
}

void scn::init_animation_system(ecs::system_factory& factory)
{
    // Bone matrices need the world transforms the transform phase just produced. In Edit too: a preview moves the bones.
    factory.register_system<update_bone_offsets_system>("scn::animation_system_matrix",
        { .phase = ecs::phase::late_update, .after = { "scn::transform_system" }, .run_in_edit = true });
}
