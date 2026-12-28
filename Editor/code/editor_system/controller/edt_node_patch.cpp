#include "edt_node_patch.h"
#include "edt_preview_clip.h"
#include <snk/scene/scn_ecs_assembler.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/model_codec/res_reference.h>
#include <snk/scene/scn_timeline_player.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/common/logger/engine_log.h>
#include <algorithm>
#include <array>
#include <exception>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

	using prefab_node = scn::prefab_desc::prefab_node;

	struct located
	{
		std::vector<std::uint64_t> path;
		const prefab_node* node = nullptr;
		bool overridden = false; // the node or an ancestor has override records
		bool overridden_above = false; // an ancestor has them: they apply to this node's subtree too
	};

	void locate_all(const prefab_node& node, std::vector<std::uint64_t>& path, bool overridden,
		std::unordered_map<std::uint64_t, located>& out)
	{
		for (const auto& child : node.children) {
			path.push_back(child.node_id);
			const bool below_records = overridden || !child.overrides.empty();
			out.emplace(child.node_id, located{ path, &child, below_records, overridden });
			locate_all(child, path, below_records, out);
			path.pop_back();
		}
	}

	// The engine types whose spawner (scn_*_desc.cpp, `assemble_*`) does `emplace_or_replace` of components built from the
	// desc alone: nothing is read from a sibling or another node, and no field can be cleared into a component the spawner
	// then leaves behind. A schema component (a module's) registers a patcher, which is the same promise.
	// world_display is found anew each frame, nothing hooks it or keeps state by its entity (as embedded_world does): once
	// something does, it leaves this list.
	// Left out on purpose, each rebuilds the world:
	//   mesh_node_desc: a cleared geometry or material leaves its geometry_component / material_desc_component (and the
	//     geometry hold) on the entity, which a rebuild would not have; the one patch of it is the material an instance's
	//     record gives (plan_material_patches), which never clears anything;
	//   skinning_desc, skin_weights_desc, bone_desc, animation_*_desc, animated_node_desc: they read the skeleton and the
	//     nodes around them and register in managers keyed by the entity.
	constexpr std::array<std::string_view, 12> k_patchable_engine_types{
		"camera_desc", "directional_light_desc", "point_light_desc", "spot_light_desc", "screen_anchor_desc", "skybox_desc", "object_desc",
		"anchor_desc", "camera_pipeline_desc", "world_display_desc", "text_desc", "particle_emitter_desc" };

	bool patchable_type(const scn::ecs_assembler& assembler, std::string_view type)
	{
		if (type.empty()) {
			return false;
		}
		if (std::ranges::find(k_patchable_engine_types, type) != k_patchable_engine_types.end()) {
			return true;
		}
		const auto* spawner = assembler.find_spawner(type);
		return spawner && spawner->patch && spawner->category == scn::spawner_category::component;
	}

	// find_prefab_ref's rule: a component that may name a prefab and has a parent desc makes the node an instance, whose
	// transform and content are placed by the prefab and its records, not by this node alone.
	bool names_a_prefab(const scn::prefab_desc::prefab_comp_node& component)
	{
		const bool may_be_prefab = component.type_name.empty() || component.type_name == "prefab_desc" || component.type_name == "world_desc";
		return may_be_prefab && component.parent_desc.is_valid();
	}

	bool names_a_prefab_in(const prefab_node& node)
	{
		return std::ranges::any_of(node.components, [](const auto& entry) { return names_a_prefab(entry.second); });
	}

	struct target
	{
		entt::entity entity = entt::null;
		const prefab_node* node = nullptr;
		const edt::scene_node_edit* edit = nullptr;
	};

	// The mesh_node_desc of one node below an instance as a rebuild spawns it (reconcile_node): the parent folded in with
	// the instance's records when there are any. Everything is decided before the first entity is touched.
	struct material_patch
	{
		entt::entity entity = entt::null;
		entt::entity holder = entt::null; // the instance node: its prefab_instance remembers the records a hot reload rebuilds from
		const prefab_node* holder_node = nullptr;
		std::string type{};
		std::string key{};
		res::res_handle<desc::desc_base> parent_desc{};
		boost::json::object own_overrides{};
		boost::json::object composed{};
		bool composed_from_records = false;
	};

	// A rebuild spawns a component with records from the merged data, without its parent desc, so nothing tracks it for a hot
	// reload of that parent: what an earlier spawn tracked goes too, as does the tracker when it holds nothing else.
	void forget_tracked(entt::registry& reg, entt::entity entity, const std::string& key)
	{
		auto* tracker = reg.try_get<scn::component_tracker>(entity);
		if (!tracker) {
			return;
		}
		tracker->tracked_components.erase(key);
		if (tracker->tracked_components.empty()) {
			reg.remove<scn::component_tracker>(entity);
		}
	}

	// What reconcile_node remembers of an instance node (scn_prefab_desc.cpp `kept_copy`, #827): the json copied into the default
	// resource, so the copy outlives whatever resource the desc's json lived in. Every field of prefab_node: a new one goes here too.
	prefab_node kept_copy(const prefab_node& node)
	{
		prefab_node copy;
		copy.name = node.name;
		copy.node_id = node.node_id;
		copy.position = node.position;
		copy.rotation = node.rotation;
		copy.scale = node.scale;
		copy.has_transform = node.has_transform;
		for (const auto& [key, component] : node.components) {
			auto& kept = copy.components[key];
			kept.type_name = component.type_name;
			kept.parent_desc = component.parent_desc;
			kept.overrides = component.overrides;
			kept.edits.reserve(component.edits.size());
			for (const auto& edit : component.edits) {
				kept.edits.push_back({ edit.path, boost::json::value(edit.value, boost::json::storage_ptr{}) });
			}
		}
		copy.overrides.reserve(node.overrides.size());
		for (const auto& record : node.overrides) {
			copy.overrides.push_back({ record.target, record.component, record.path, boost::json::value(record.value, boost::json::storage_ptr{}),
				record.op, record.type_version });
		}
		copy.children.reserve(node.children.size());
		for (const auto& child : node.children) {
			copy.children.push_back(kept_copy(child));
		}
		return copy;
	}

	const prefab_node* child_with_id(const prefab_node& node, std::uint64_t id)
	{
		const auto found = std::ranges::find(node.children, id, &prefab_node::node_id);
		return found == node.children.end() ? nullptr : &*found;
	}

	// What mesh_node_desc::read_reference accepts and makes a handle of; anything else leaves the entity without a material in a
	// rebuild, which a patch cannot copy.
	bool has_material(const boost::json::object& composed)
	{
		const boost::json::value* material = composed.if_contains("material");
		if (!material) {
			return false;
		}
		if (const boost::json::string* tag = material->if_string()) {
			return !tag->empty();
		}
		const boost::json::object* inline_desc = material->if_object();
		if (inline_desc && inline_desc->contains("__type") && inline_desc->at("__type").is_string()) {
			return true;
		}
		return res::reference_from_json(*material).has_value();
	}

	// The material of each target of `edit` below the instance node `holder`, found the way the rebuild finds it: the node
	// expanded once (`expand_instance`), so what the records of the holder make of it is what is read. Nothing but the
	// plain node and mesh_node_desc of each target below it is accepted; anything else is a rebuild.
	bool plan_material_patches(const scn::ecs_assembler& assembler, const entt::registry& reg, const scn::node_index& index, const located& holder,
		const edt::scene_node_edit& edit, std::vector<material_patch>& out)
	{
		if (holder.overridden_above || edit.transform || edit.name || !edit.components.empty()) {
			return false;
		}
		prefab_node expanded;
		res::tag source;
		if (!scn::expand_instance(assembler, *holder.node, expanded, source)) {
			return false;
		}
		for (const auto& [target_path, key] : edit.material_targets) {
			const prefab_node* node = &expanded;
			for (const std::uint64_t id : target_path) {
				node = child_with_id(*node, id);
				if (!node || !node->overrides.empty()) {
					return false;
				}
			}
			if (names_a_prefab_in(*node)) {
				return false;
			}
			const auto component = node->components.find(key);
			if (component == node->components.end()) {
				return false;
			}
			std::vector<std::uint64_t> path = holder.path;
			path.insert(path.end(), target_path.begin(), target_path.end());
			const entt::entity entity = index.find(path);
			material_patch patch{ .entity = entity, .holder = index.find(holder.path), .holder_node = holder.node, .key = key };
			const auto& cnode = component->second;
			std::shared_ptr<desc::desc_base> parent;
			if (cnode.parent_desc.is_valid() && !cnode.parent_desc.has_error() && cnode.parent_desc.get_tag().is_valid()) {
				parent = assembler.get_resource_system().require_sync<desc::desc_base>(cnode.parent_desc.get_tag()).get_sync();
			}
			patch.type = cnode.type_name.empty() && parent ? std::string{ parent->get_type() } : cnode.type_name;
			if (patch.type != "mesh_node_desc" || std::ranges::count_if(node->components, [](const auto& entry) {
					return entry.second.type_name == "mesh_node_desc" || entry.second.type_name.empty();
				}) != 1) {
				return false;
			}
			patch.composed = scn::compose_component_json(cnode, parent.get(), assembler.get_desc_system());
			if (!has_material(patch.composed)) {
				return false;
			}
			patch.composed_from_records = !cnode.edits.empty();
			if (!patch.composed_from_records) {
				patch.parent_desc = cnode.parent_desc;
				patch.own_overrides = cnode.overrides;
			}
			if (entity == entt::null || !reg.valid(entity) || !reg.all_of<scn::mesh_component, scn::material_desc_component>(entity)) {
				return false;
			}
			out.push_back(std::move(patch));
		}
		return true;
	}

}

bool edt::patch_live_nodes(const scn::world_desc& desc, entt::registry& reg, const scn::ecs_assembler& assembler,
	std::span<const scene_node_edit> edits)
{
	std::unordered_map<std::uint64_t, located> nodes;
	std::vector<std::uint64_t> path;
	if (!desc.get_root().overrides.empty()) {
		return false;
	}
	locate_all(desc.get_root(), path, false, nodes);

	std::vector<target> targets;
	std::vector<material_patch> materials;
	targets.reserve(edits.size());
	const scn::node_index& index = scn::node_index::get(reg);
	for (const auto& edit : edits) {
		const auto found = nodes.find(edit.id);
		if (found != nodes.end() && !edit.material_targets.empty()) {
			if (!plan_material_patches(assembler, reg, index, found->second, edit, materials)) {
				return false;
			}
			continue;
		}
		if (found == nodes.end() || found->second.overridden) {
			return false;
		}
		const prefab_node& node = *found->second.node;
		for (const auto& [name, component] : node.components) {
			if (names_a_prefab(component)) {
				return false;
			}
		}
		for (const auto& name : edit.components) {
			const auto component = node.components.find(name);
			if (component == node.components.end() || !patchable_type(assembler, component->second.type_name)
				|| (component->second.parent_desc.is_valid() && component->second.parent_desc.has_error())) {
				return false;
			}
		}
		const entt::entity entity = index.find(found->second.path);
		if (entity == entt::null || !reg.valid(entity)) {
			return false;
		}
		targets.push_back({ entity, &node, &edit });
	}

	end_timeline_previews(reg);

	try {
		for (const auto& patch : materials) {
			if (patch.composed_from_records) {
				assembler.assemble_and_apply(reg, patch.entity, patch.type, {}, patch.composed, patch.key);
				forget_tracked(reg, patch.entity, patch.key);
			} else {
				assembler.assemble_and_apply(reg, patch.entity, patch.type, patch.parent_desc, patch.own_overrides, patch.key);
			}
		}
		std::unordered_set<entt::entity> remembered;
		for (const auto& patch : materials) {
			if (!reg.valid(patch.holder) || !remembered.insert(patch.holder).second) {
				continue;
			}
			if (auto* instance = reg.try_get<scn::prefab_instance>(patch.holder)) {
				instance->local_overrides = kept_copy(*patch.holder_node);
			}
		}
		for (const auto& [entity, node, edit] : targets) {
			if (edit->transform) {
				reg.get_or_emplace<scn::local_transform>(entity).local = node->get_local_transform();
				if (reg.ctx().contains<ecs::event<scn::transform_updated>>()) {
					reg.ctx().get<ecs::event<scn::transform_updated>>().emit(entity);
				}
			}
			if (edit->name) {
				const std::string name = node->name.empty() ? std::string{ "unnamed_child" } : node->name;
				reg.emplace_or_replace<scn::name_component>(entity, scn::name_component{ .name = name });
			}
			for (const auto& comp_name : edit->components) {
				const auto& component = node->components.at(comp_name);
				assembler.assemble_and_apply(reg, entity, component.type_name, component.parent_desc, component.overrides, comp_name);
			}
		}
	} catch (const std::exception& error) {
		egLOG_WARN("Editor/Patch", "a node patch failed, the world is rebuilt: {}", error.what());
		return false;
	}
	return true;
}

bool edt::instance_placement_preview::apply(entt::registry& reg, const scn::prefab_desc::prefab_node& node)
{
	const std::vector<std::uint64_t> path{ node.node_id };
	const entt::entity entity = scn::node_index::get(reg).find(path);
	if (!reg.valid(entity)) return false;
	end_timeline_previews(reg);
	auto& live = reg.get_or_emplace<scn::local_transform>(entity);
	// A matrix this preview did not leave there is the entity's own: rebuilt, moved by the gizmo or another node's.
	if (entity != m_entity || live.local != m_written) {
		m_entity = entity;
		m_origin = live.local;
	}
	m_written = node.has_transform ? node.get_local_transform() : m_origin;
	live.local = m_written;
	if (reg.ctx().contains<ecs::event<scn::transform_updated>>()) {
		reg.ctx().get<ecs::event<scn::transform_updated>>().emit(entity);
	}
	return true;
}

void edt::end_timeline_previews(entt::registry& reg)
{
	std::vector<entt::entity> previewing;
	for (auto [entity, player] : reg.view<scn::timeline_player>().each()) {
		if (player.preview) previewing.push_back(entity);
	}
	// A player whose binding is let go is released by the world at once (its replace signal), else on its next frame.
	for (const entt::entity entity : previewing) {
		reg.patch<scn::timeline_player>(entity, [&reg, entity](scn::timeline_player& player) {
			player.preview = false;
			put_own_clip_back(reg, entity, player);
			player.runtime.reset();
		});
		// Before anything is assembled over the node: a player added by the edit is a fresh one.
		drop_temporary_player(reg, entity);
	}
}
