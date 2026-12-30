#include <snk/scene/scn_animation_job.h>
#include <snk/scene/scn_model.h>
#include <snk/common/mem_allocator.h>
#include <snk/common/text_escape.h>
#include "level/scn_bone_problem_rows.h"
#include <algorithm>
#include <format>
#include <memory_resource>
#include <optional>
#include <vector>

namespace
{
    // The skeletons of one pass over the bones, each the nearest model above its bones (#2241): a palette, or the skeleton
    // of a model whose skinned meshes were removed (#2246), which has none to write to. A climb ends at the first bone whose
    // skeleton is known, so a skeleton costs one step per bone, not one per level. Kept for the pass only: a bone may hang
    // elsewhere by the next frame.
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
            while (!m_reg.any_of<scn::bone_matrices_component, scn::skeleton_component>(root)) {
                const auto above = parent_in_skeleton(root);
                if (!above) break;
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

namespace
{
// Far past any character; a number from a broken file must not size a palette.
constexpr int k_max_palette_bones = 4096;

std::string node_name(const entt::registry& reg, entt::entity node)
{
    const auto* name = reg.try_get<scn::name_component>(node);
    return name && !name->name.empty() ? text_escape::escaped_text(name->name, 128) : std::string{ "?" };
}

struct unplaced_bones
{
    std::size_t count = 0;
    entt::entity first = entt::null;
    entt::entity skeleton = entt::null;
};

void report_unplaced(entt::registry& reg, const unplaced_bones& unplaced)
{
    auto* problems = reg.ctx().find<scn::bone_place_problems>();
    if (!problems && unplaced.count == 0) return;
    if (!problems) problems = &reg.ctx().emplace<scn::bone_place_problems>();
    problems->rows.clear();
    if (unplaced.count == 0) return;
    problems->rows.push_back(std::format("{} bone(s) have no matrix, their vertices stay in the bind pose: a bone's number is from 0 to {}. "
        "The first is '{}' of the model '{}'", unplaced.count, k_max_palette_bones - 1, node_name(reg, unplaced.first),
        node_name(reg, unplaced.skeleton)));
}
}

void update_bone_offsets_system(
    entt::registry& reg,
    entt::view<entt::get_t<const scn::bone_component, const scn::world_transform>> bones_view
)
{
    skeleton_roots roots(reg);
    unplaced_bones unplaced;
    for (auto&& [ent, bone, transform] : bones_view.each()) {
        const entt::entity skeleton_root = roots.of(ent);
        auto* matrices_comp = reg.try_get<scn::bone_matrices_component>(skeleton_root);
        if (!matrices_comp) continue;
        // The limit is on growth alone: a palette already that long has a place for the bone.
        const bool placed = bone.index >= 0 && static_cast<std::size_t>(bone.index) < matrices_comp->matrices.size();
        if (!placed && (bone.index < 0 || bone.index >= k_max_palette_bones)) {
            if (unplaced.count++ == 0) {
                unplaced.first = ent;
                unplaced.skeleton = skeleton_root;
            }
            continue;
        }
        // A prefab imported before #2237 names fewer bones than its weights number: the palette grows to the bone.
        const auto index = static_cast<std::size_t>(bone.index);
        if (index >= matrices_comp->matrices.size()) {
            matrices_comp->matrices.resize(index + 1, glm::mat4{ 1.0f });
            if (auto* skeleton = reg.try_get<scn::skeleton_component>(skeleton_root)) {
                skeleton->bone_count = std::max(skeleton->bone_count, bone.index + 1);
            }
        }
        matrices_comp->matrices[index] = transform.world * bone.offset;
    }
    report_unplaced(reg, unplaced);
}

void scn::init_animation_system(ecs::system_factory& factory)
{
    // Bone matrices need the world transforms the transform phase just produced. In Edit too: a preview moves the bones.
    factory.register_system<update_bone_offsets_system>("scn::animation_system_matrix",
        { .phase = ecs::phase::late_update, .after = { "scn::transform_system" }, .run_in_edit = true });
}
