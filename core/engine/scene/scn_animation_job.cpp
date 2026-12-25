#include <snk/scene/scn_animation_job.h>
#include <snk/scene/scn_mesh_nodes.hpp>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_animation_collection_desc.h>
#include <snk/ecs/ecs_bus.hpp>
#include <snk/ecs/ecs_event.hpp>
#include <snk/scene/scn_animation.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/mem_allocator.h>
#include <algorithm>
#include <memory_resource>
#include <optional>
#include <utility>
#include <vector>

static entt::entity find_skeleton_root(entt::registry& reg, entt::entity ent)
{
    entt::entity current = ent;
    while (auto* pc = reg.try_get<scn::parent_component>(current)) {
        if (reg.all_of<scn::scene_anchor_component>(pc->parent)) break;
        current = pc->parent;
    }
    return current;
}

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

void update_animation_controllers_system(
    const scn::delta_time& dt,
    entt::view<entt::get_t<scn::animation_controller_component>> controllers,
    ecs::event_writer<scn::animation_finished>& finished)
{
    for (auto [ent, ctrl] : controllers.each()) {
        if (!ctrl.playing) continue;
        ctrl.current_time += dt.dt * ctrl.speed;
        const float tps = ctrl.ticks_per_second > 0 ? ctrl.ticks_per_second : 25.0f;
        const float time_in_ticks = ctrl.current_time * tps;
        if (time_in_ticks > ctrl.duration) {
            if (ctrl.loop) {
                ctrl.current_time = 0.f;
            } else {
                ctrl.current_time = ctrl.duration / tps;
                ctrl.playing = false;
                // A set whose bus does not carry the type (a standalone test set) has nobody to tell.
                if (finished.bound()) finished.emit({ ent, ctrl.current_animation });
            }
        }
    }
}

void update_nodes_animation_system(
    entt::registry& reg,
    entt::view<entt::get_t<const scn::animated_node_component>> anim_nodes_view,
    ecs::event<scn::transform_updated>& event)
{
    const auto* controllers = std::as_const(reg).storage<scn::animation_controller_component>();
    scn::clip_per_root<scn::animation_clip_desc> clips(controllers ? controllers->size() : 0);
    for (auto [ent, anim_node_comp] : anim_nodes_view.each()) {
        entt::entity root = find_skeleton_root(reg, ent);
        auto* ctrl = reg.try_get<scn::animation_controller_component>(root);
        if (!ctrl) continue;
        if (!ctrl->playing) continue;

        auto* clips_comp = reg.try_get<scn::animation_collection_component>(root);
        if (!clips_comp) continue;

        const auto* clip = clips.get(root, [&] { return clips_comp->find(ctrl->current_animation); });
        if (!clip) continue;

        auto ch_it = clip->channels.find(anim_node_comp.node_name);
        if (ch_it == clip->channels.end()) continue;

        const float tps = ctrl->ticks_per_second > 0 ? ctrl->ticks_per_second : 25.0f;
        float ticks = std::fmod(ctrl->current_time * tps, ctrl->duration);

        const auto& anim_node = ch_it->second;

        glm::vec3 scaling;
        scn::calc_interpolated_scaling(scaling, ticks, anim_node);
        glm::mat4 scaling_m = glm::scale(scaling);

        glm::quat rotation_q;
        scn::calc_interpolated_rotation(rotation_q, ticks, anim_node);
        glm::mat4 rotation_m = glm::toMat4(rotation_q);

        glm::vec3 translation;
        scn::calc_interpolated_position(translation, ticks, anim_node);
        glm::mat4 translation_m = glm::translate(translation);

        auto local = translation_m * rotation_m * scaling_m;
        reg.get_or_emplace<scn::local_transform>(ent).local = local;
        event.emit(ent);
    }
}
void scn::calc_interpolated_scaling(glm::vec3& Out, float AnimationTimeTicks, const scn::animation_node& anim)
{
    if (anim.scale_keys.empty()) { Out = glm::vec3{1.0f}; return; }
    if (anim.scale_keys.size() == 1) {
        Out = anim.scale_keys[0].value;
        return;
    }

    std::size_t ScalingIndex = find_keyframe_index(anim.scale_keys, AnimationTimeTicks);
    std::size_t NextScalingIndex = ScalingIndex + 1;

    float t1 = anim.scale_keys[ScalingIndex].time;
    float t2 = anim.scale_keys[NextScalingIndex].time;
    float DeltaTime = t2 - t1;
    float Factor = std::clamp((AnimationTimeTicks - t1) / DeltaTime, 0.0f, 1.f);
    assert(Factor >= 0.0f && Factor <= 1.0f);
    const glm::vec3& Start = anim.scale_keys[ScalingIndex].value;
    const glm::vec3& End = anim.scale_keys[NextScalingIndex].value;
    glm::vec3 Delta = End - Start;
    Out = Start + Factor * Delta;
}

void scn::calc_interpolated_position(glm::vec3& Out, float AnimationTimeTicks, const scn::animation_node& anim)
{
    if (anim.pos_keys.empty()) { Out = glm::vec3{0.0f}; return; }
    if (anim.pos_keys.size() == 1) {
        Out = anim.pos_keys[0].value;
        return;
    }

    std::size_t PositionIndex = find_keyframe_index(anim.pos_keys, AnimationTimeTicks);
    std::size_t NextPositionIndex = PositionIndex + 1;

    float t1 = (float)anim.pos_keys[PositionIndex].time;
    float t2 = (float)anim.pos_keys[NextPositionIndex].time;
    float DeltaTime = t2 - t1;
    float Factor = std::clamp((AnimationTimeTicks - t1) / DeltaTime, 0.0f, 1.f);

    const glm::vec3& Start = anim.pos_keys[PositionIndex].value;
    const glm::vec3& End = anim.pos_keys[NextPositionIndex].value;
    glm::vec3 Delta = End - Start;
    Out = Start + Factor * Delta;
}

void scn::calc_interpolated_rotation(glm::quat& Out, float AnimationTimeTicks, const scn::animation_node& anim)
{
    if (anim.rotate_keys.empty()) { Out = glm::quat{1.0f, 0.0f, 0.0f, 0.0f}; return; }
    if (anim.rotate_keys.size() == 1) {
        Out = anim.rotate_keys[0].value;
        return;
    }

    std::size_t RotationIndex = find_keyframe_index(anim.rotate_keys, AnimationTimeTicks);
    std::size_t NextRotationIndex = RotationIndex + 1;

    float t1 = (float)anim.rotate_keys[RotationIndex].time;
    float t2 = (float)anim.rotate_keys[NextRotationIndex].time;
    float DeltaTime = t2 - t1;
    float Factor = std::clamp((AnimationTimeTicks - t1) / DeltaTime, 0.0f, 1.f);

    const glm::quat& StartRotationQ = anim.rotate_keys[RotationIndex].value;
    const glm::quat& EndRotationQ = anim.rotate_keys[NextRotationIndex].value;
    Out = glm::slerp(StartRotationQ, EndRotationQ, Factor);
}

void scn::init_animation_system(ecs::system_factory& factory)
{
    // Animation keeps ticking in the editor viewport, hence run_in_edit.
    factory.register_system<update_animation_controllers_system>("scn::animation_controller_update",
        { .phase = ecs::phase::update, .run_in_edit = true });
    factory.register_system<update_nodes_animation_system>("scn::animation_system_node",
        { .phase = ecs::phase::update, .after = { "scn::animation_controller_update" }, .run_in_edit = true });
    // Bone matrices need the world transforms the transform phase just produced.
    factory.register_system<update_bone_offsets_system>("scn::animation_system_matrix",
        { .phase = ecs::phase::late_update, .after = { "scn::transform_system" }, .run_in_edit = true });
}
