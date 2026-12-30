#include <snk/scene/scn_skinning_desc.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/model_codec/res_tag.h>

void scn::skinning_desc::deserialize(desc::desc_system& desc_system, const json::object& data)
{
	if (auto const* p = data.if_contains("bone_count"))
		bone_count = p->to_number<int>();
	if (auto const* p = data.if_contains("skinning_tag"))
		skinning_tag = json::value_to<res::tag>(*p);
}

void scn::skinning_desc::serialize(json::object& data) const
{
	data["bone_count"] = bone_count;
	if (skinning_tag.is_valid())
		data["skinning_tag"] = json::value_from(skinning_tag);
}

// Not the topmost node: models standing under one node would write their bones into one palette (#2241).
static entt::entity find_model_root(entt::registry& reg, entt::entity mesh_entity, const res::tag& model)
{
	entt::entity instance = entt::null;
	entt::entity current = mesh_entity;
	while (true) {
		// Put there by the model's weights. A prefab_instance would not do: a variant of the model names its own file.
		const auto* skeleton = reg.try_get<scn::skeleton_component>(current);
		if (skeleton && skeleton->skinning_tag == model) return current;
		// Without the model's tag: the nearest instance, or skeleton, where the climb of its bones ends too.
		if (instance == entt::null && reg.any_of<scn::prefab_instance, scn::skeleton_component>(current)) instance = current;
		const auto* parent = reg.try_get<scn::parent_component>(current);
		if (!parent || reg.all_of<scn::scene_anchor_component>(parent->parent)) break;
		current = parent->parent;
	}
	return instance != entt::null ? instance : current;
}

void scn::assemble_skinning(entt::registry& reg, entt::entity e, const skinning_desc& desc, std::string_view name)
{
	const entt::entity skeleton_root = find_model_root(reg, e, desc.skinning_tag);

	// Ensure skeleton_component exists on root
	if (!reg.all_of<scn::skeleton_component>(skeleton_root)) {
		reg.emplace<scn::skeleton_component>(skeleton_root,
			scn::skeleton_component{ .skinning_tag = desc.skinning_tag, .bone_count = desc.bone_count });
	} else {
		// Update bone_count if this mesh has more bones
		auto& skel = reg.get<scn::skeleton_component>(skeleton_root);
		if (desc.bone_count > skel.bone_count) {
			skel.bone_count = desc.bone_count;
		}
		if (!skel.skinning_tag.is_valid() && desc.skinning_tag.is_valid()) {
			skel.skinning_tag = desc.skinning_tag;
		}
	}

	// Ensure bone_matrices_component exists on skeleton root (not on mesh)
	if (desc.bone_count > 0) {
		if (!reg.all_of<scn::bone_matrices_component>(skeleton_root)) {
			auto& bm = reg.emplace<scn::bone_matrices_component>(skeleton_root);
			bm.matrices.resize(desc.bone_count, glm::mat4{ 1.0f });
		} else {
			auto& bm = reg.get<scn::bone_matrices_component>(skeleton_root);
			if ((int)bm.matrices.size() < desc.bone_count) {
				bm.matrices.resize(desc.bone_count, glm::mat4{ 1.0f });
			}
		}
	}

	// Set skinning_component on the mesh entity with reference to skeleton root
	reg.emplace_or_replace<scn::skinning_component>(e,
		scn::skinning_component{ .skinning_tag = desc.skinning_tag, .skeleton_entity = skeleton_root });
}
