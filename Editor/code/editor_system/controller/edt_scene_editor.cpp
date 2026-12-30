#include "edt_scene_editor.h"
#include "edt_component_names.h"
#include <boost/json.hpp>
#include <snk/desc/desc_system.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/scene/scn_local_lights.h>
#include "edt_scene_document.h"
#include <snk/editor/edt_editor_services.h>
#include "edt_override_edit.h"
#include "edt_node_patch.h"
#include "edt_node_transform.h"
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/scn_animated_trs.h>
#include <snk/scene/scn_model.h>
#include <snk/desc/desc_node_id.h>
#include <snk/common/logger/engine_log.h>
#include <entt/entt.hpp>
#include <algorithm>
#include <utility>

edt::scene_editor::scene_editor(scene_document& state, editor_services& services)
	: m_state(state)
	, m_services(services)
{
	m_state.set_pusher([this] { return serialize_and_push(); });
	m_state.set_world_reloader([this](std::size_t index) { return reload_world(index); });
	m_state.set_node_patcher([this](std::span<const scene_node_edit> edits) { return patch_nodes(edits); });
	m_state.set_placement_previewer([this](const prefab_node& node) { return preview_placement(node); });
}

edt::scene_editor::~scene_editor()
{
	m_state.set_pusher(nullptr);
	m_state.set_world_reloader(nullptr);
	m_state.set_node_patcher(nullptr);
	m_state.set_placement_previewer(nullptr);
}

namespace {

// A sun, a sky and a UI element are not where their node stands.
bool stands_somewhere(std::string_view type_name)
{
	return type_name != "directional_light_desc" && type_name != "skybox_desc" && !type_name.starts_with("ui_");
}

}

// ─── Entity CRUD ─────────────────────────────────────────────────────────────

void edt::scene_editor::create_entity(const std::string& type_name)
{
	if (edits_locked()) return;
	std::string base = (type_name == "Empty" || type_name.empty()) ? "Entity" : component_display_name(type_name);
	std::string key  = make_unique_key(base);

	prefab_node node;
	node.name = key;
	node.node_id = desc::new_node_id();

	if (type_name != "Empty" && !type_name.empty()) {
		scn::prefab_desc::prefab_comp_node comp;
		comp.type_name = type_name;
		node.components[type_name] = std::move(comp);
	}

	auto* world = m_state.active_world_desc();
	if (!world) return;
	if (placement && stands_somewhere(type_name)) {
		if (const std::optional<glm::vec3> position = placement()) place_node(node, *position, nullptr);
	}
	if (on_before_modify) on_before_modify();
	world->get_root().children.push_back(std::move(node));
	m_state.commit("Create entity");
}

void edt::scene_editor::move_node(uint64_t node_id, const glm::vec3& position)
{
	if (edits_locked()) return;
	auto* world = m_state.active_world_desc();
	auto* node = world ? find_node_by_id(world->get_root().children, node_id) : nullptr;
	if (!node) return;
	node->position = position;
	node->has_transform = true;
	m_state.commit("Move into view");
}

void edt::scene_editor::place_node(prefab_node& node, const glm::vec3& position, const prefab_node* prefab_root)
{
	if (prefab_root) {
		node.rotation = prefab_root->rotation;
		node.scale = prefab_root->scale;
	}
	node.position = position;
	node.has_transform = true;
}

void edt::scene_editor::create_entity_from_node(prefab_node node)
{
	if (edits_locked()) return;
	if (node.node_id == desc::invalid_node_id)
		node.node_id = desc::new_node_id();
	auto* world = m_state.active_world_desc();
	if (!world) return;
	if (on_before_modify) on_before_modify();
	world->get_root().children.push_back(std::move(node));
	m_state.commit("Create entity from node");
}

void edt::scene_editor::delete_entity(uint64_t node_id)
{
	if (edits_locked()) return;
	auto* world = m_state.active_world_desc();
	if (!world) return;
	if (on_before_modify) on_before_modify();
	remove_node_by_id(world->get_root().children, node_id);
	m_state.commit("Delete entity");
}

void edt::scene_editor::delete_entities(const std::vector<uint64_t>& node_ids)
{
	if (edits_locked()) return;
	auto* world = m_state.active_world_desc();
	if (node_ids.empty() || !world) return;
	if (on_before_modify) on_before_modify();
	auto& root_children = world->get_root().children;
	for (uint64_t id : node_ids)
		remove_node_by_id(root_children, id);
	m_state.commit("Delete entities");
}

void edt::scene_editor::duplicate_entity(uint64_t node_id)
{
	if (edits_locked()) return;
	auto* world = m_state.active_world_desc();
	if (!world) return;
	auto* siblings = find_parent_children(world->get_root().children, node_id);
	if (!siblings) return;

	auto it = std::find_if(siblings->begin(), siblings->end(),
		[&](const prefab_node& n) { return n.node_id == node_id; });
	if (it == siblings->end()) return;

	prefab_node copy = *it;
	copy.name = make_unique_key(copy.name + "_copy");
	scn::regenerate_node_ids(copy);

	if (on_before_modify) on_before_modify();
	siblings->insert(it + 1, std::move(copy));
	m_state.commit("Duplicate entity");
}

void edt::scene_editor::duplicate_entities(const std::vector<uint64_t>& node_ids)
{
	if (edits_locked()) return;
	auto* world = m_state.active_world_desc();
	if (node_ids.empty() || !world) return;
	if (on_before_modify) on_before_modify();
	auto& root_children = world->get_root().children;
	// All copies first: a copy of a parent must not hold the copies of its children made in the same call.
	std::vector<std::pair<uint64_t, prefab_node>> copies;
	for (uint64_t id : node_ids) {
		const auto* node = find_node_by_id(root_children, id);
		if (!node) continue;
		prefab_node copy = *node;
		copy.name = make_unique_key(copy.name + "_copy");
		scn::regenerate_node_ids(copy);
		copies.emplace_back(id, std::move(copy));
	}
	for (auto& [id, copy] : copies) {
		// Found anew each time: an insertion into the parent's list moves the parent and with it the list of its children.
		auto* siblings = find_parent_children(root_children, id);
		const auto original = std::ranges::find(*siblings, id, &prefab_node::node_id);
		siblings->insert(original + 1, std::move(copy));
	}
	m_state.commit("Duplicate entities");
}

void edt::scene_editor::reparent_entity(uint64_t node_id, uint64_t new_parent_id, int insert_index)
{
	if (edits_locked()) return;
	auto* world = m_state.active_world_desc();
	if (!world) return;
	auto& root_children = world->get_root().children;

	auto* current_siblings = find_parent_children(root_children, node_id);
	if (!current_siblings) return;

	auto* dragged = find_node_by_id(root_children, node_id);
	if (!dragged) return;
	if (new_parent_id == node_id) return;
	if (new_parent_id != desc::invalid_node_id && find_node_by_id(dragged->children, new_parent_id))
		return;

	auto src_it = std::find_if(current_siblings->begin(), current_siblings->end(),
		[&](const prefab_node& n) { return n.node_id == node_id; });
	if (src_it == current_siblings->end()) return;

	if (on_before_modify) on_before_modify();
	prefab_node moved = std::move(*src_it);
	current_siblings->erase(src_it);

	if (insert_index == -1) {
		if (new_parent_id == desc::invalid_node_id) {
			root_children.push_back(std::move(moved));
		} else {
			auto* target = find_node_by_id(root_children, new_parent_id);
			if (target)
				target->children.push_back(std::move(moved));
			else
				root_children.push_back(std::move(moved));
		}
	} else {
		auto* target_siblings = find_parent_children(root_children, new_parent_id);
		if (!target_siblings) {
			root_children.push_back(std::move(moved));
		} else {
			auto dst_it = std::find_if(target_siblings->begin(), target_siblings->end(),
				[&](const prefab_node& n) { return n.node_id == new_parent_id; });
			if (dst_it != target_siblings->end()) {
				if (insert_index == 1) ++dst_it;
				target_siblings->insert(dst_it, std::move(moved));
			} else {
				target_siblings->push_back(std::move(moved));
			}
		}
	}

	m_state.commit("Reparent entity");
}

void edt::scene_editor::on_transform_committed(
	std::span<const uint64_t> path, glm::vec3 pos, glm::vec3 rot, glm::vec3 scale)
{
	if (edits_locked()) return;
	for (const glm::vec3& part : { pos, rot, scale }) {
		if (glm::any(glm::isinf(part)) || glm::any(glm::isnan(part))) return;
	}
	auto* world = m_state.active_world_desc();
	if (!world) return;
	auto address = resolve_node_path(world->get_root().children, path);
	if (!address.owner) return;

	// The gizmo's numbers come from the matrix, which may come apart into another rotation and scale than the node's own
	// (a mirrored one): only the parts that place the node elsewhere are taken.
	prefab_node moved;
	moved.position = pos;
	moved.rotation = rot;
	moved.scale    = scale;
	const glm::mat4 local = moved.get_local_transform();

	if (address.target.empty()) {
		auto& node = *address.owner;
		take_placement(node, local);
		node.has_transform = true;
	} else {
		if (!m_services.assembler()) return;
		const auto base = override_edit::find_base_node(*m_services.assembler(), *address.owner, address.target, m_state.active_world_tag());
		if (!base) {
			egLOG_WARN("editor", "no node below '{}' for the committed transform", address.owner->name);
			return;
		}
		prefab_node placed = *base;
		override_edit::effective_transform(*address.owner, address.target, *base, placed.position, placed.rotation, placed.scale);
		take_placement(placed, local);
		override_edit::write_transform(*address.owner, address.target, *base, placed.position, placed.rotation, placed.scale);
	}
	m_state.commit("Move entity");
}

namespace
{
	namespace json = boost::json;

	using prefab_node = scn::prefab_desc::prefab_node;

	// A parsed component keeps its type aside, not in its data; one written as a reference has only the parent's.
	bool is_of_type(const scn::prefab_desc::prefab_comp_node& component, std::string_view type)
	{
		if (!component.type_name.empty()) return component.type_name == type;
		if (!component.parent_desc.is_valid()) return false;
		component.parent_desc.wait();
		return component.parent_desc.is_ready() && component.parent_desc->get_type() == type;
	}

	std::optional<std::string> key_of_type(const prefab_node& node, std::initializer_list<std::string_view> types)
	{
		for (const auto& [key, component] : node.components) {
			if (std::ranges::any_of(types, [&component](std::string_view type) { return is_of_type(component, type); })) return key;
		}
		return std::nullopt;
	}

	void set_offsets(json::object& anchor, const edt::moved_element& moved)
	{
		anchor["offset_min"] = json::array{ moved.offset_min.x, moved.offset_min.y };
		anchor["offset_max"] = json::array{ moved.offset_max.x, moved.offset_max.y };
	}
}

bool edt::scene_editor::write_component_fields(std::span<const std::uint64_t> path,
	std::initializer_list<std::string_view> types, const std::function<void(json::object&)>& set)
{
	auto* world = m_state.active_world_desc();
	if (!world) return false;
	const auto address = resolve_node_path(world->get_root().children, path);
	if (!address.owner) return false;
	if (address.target.empty()) {
		if (const auto own = key_of_type(*address.owner, types)) {
			set(address.owner->components.at(*own).overrides);
			return true;
		}
	}
	// The component comes from the prefab the node instantiates: override records on the instance.
	const desc::desc_system* descs = m_services.descs();
	if (!m_services.assembler() || !descs) return false;
	const auto base = override_edit::find_base_node(*m_services.assembler(), *address.owner, address.target, m_state.active_world_tag());
	const auto key = base ? key_of_type(*base, types) : std::nullopt;
	if (!key) {
		egLOG_WARN("editor", "no '{}' to edit below '{}'", *types.begin(), address.owner->name);
		return false;
	}
	const auto& component = base->components.at(*key);
	const auto type = std::ranges::find_if(types, [&component](std::string_view name) { return is_of_type(component, name); });
	const json::object value = override_edit::component_json(component);
	json::object edited = override_edit::effective_component(*address.owner, address.target, *key, value);
	set(edited);
	override_edit::write_component(*address.owner, address.target, *key, value, edited, descs, descs->find_schema(*type));
	return true;
}

bool edt::scene_editor::on_ui_moved(std::span<const moved_element> moved)
{
	if (edits_locked()) return false;
	bool changed = false;
	for (const moved_element& element : moved) {
		changed = write_component_fields(element.path, { scn::ui_anchor_desc::__type },
			[&element](json::object& anchor) { set_offsets(anchor, element); }) || changed;
	}
	if (changed) m_state.commit("Move UI element");
	return changed;
}

bool edt::scene_editor::on_light_changed(const light_change& change)
{
	if (edits_locked()) return false;
	const bool written = write_component_fields(change.path, { scn::point_light_desc::__type, scn::spot_light_desc::__type },
		[&change](json::object& light) {
			if (change.range) light["range"] = *change.range;
			if (change.inner_angle) light["inner_angle"] = *change.inner_angle;
			if (change.outer_angle) light["outer_angle"] = *change.outer_angle;
		});
	if (written) m_state.commit("Change light");
	return written;
}

// ─── Desc ↔ ECS sync ────────────────────────────────────────────────────────

bool edt::scene_editor::edits_locked() const
{
	if (!m_state.edits_locked()) return false;
	egLOG_WARN("play", "the scene is playing: stop Play to edit");
	return true;
}

bool edt::scene_editor::serialize_and_push()
{
	return m_state.has_active_world() && reload_world(static_cast<std::size_t>(m_state.active_world_idx));
}

bool edt::scene_editor::reload_world(std::size_t index)
{
	if (!m_state.editor_tag.is_valid() || index >= m_state.world_descs.size()) return false;
	auto ctx_mgr = m_services.ctx_manager.lock();
	if (!ctx_mgr || !m_services.sfactory() || !m_services.assembler()) return false;

	const scn::world_desc& world_desc = m_state.world_descs[index];
	const std::string world_name = index < m_state.world_names.size()
		? m_state.world_names[index]
		: std::string(world_desc.get_name());

	scn::context_set& lvl = ctx_mgr->level_set();
	if (!lvl.has(world_name))
		return false;

	// The editor camera lives in the active world only.
	const bool active = static_cast<int>(index) == m_state.active_world_idx;
	if (active && on_save_camera) on_save_camera(lvl.get(world_name).state());
	// TODO: Better just save the world on a disk. hot reload system will take care of reloading it in the editor and the game.
	lvl.reload_context(world_name, world_desc, *m_services.sfactory(), *m_services.assembler(), m_state.world_tag(index));
	if (active && on_inject_camera) on_inject_camera(lvl.get(world_name).state());

	return true;
}

bool edt::scene_editor::patch_nodes(std::span<const scene_node_edit> edits)
{
	// The same preconditions as reload_world: a patch that cannot be followed by the rebuild is not started.
	const std::string* world_name = m_state.active_world_name();
	auto ctx_mgr = m_services.ctx_manager.lock();
	if (!m_state.editor_tag.is_valid() || !world_name || !ctx_mgr || !m_services.sfactory() || !m_services.assembler()
		|| !m_state.has_active_world()) return false;
	scn::context_set& lvl = ctx_mgr->level_set();
	if (!lvl.has(*world_name)) return false;
	const std::size_t index = static_cast<std::size_t>(m_state.active_world_idx);
	if (index >= m_state.world_descs.size()) return false;
	for (const auto& edit : edits) {
		if (edit.world != index) return false;
	}
	return patch_live_nodes(m_state.world_descs[index], lvl.get(*world_name).state(), *m_services.assembler(), edits);
}

bool edt::scene_editor::preview_placement(const prefab_node& node)
{
	const std::string* world_name = m_state.active_world_name();
	auto ctx_mgr = m_services.ctx_manager.lock();
	if (!world_name || !ctx_mgr) return false;
	scn::context_set& lvl = ctx_mgr->level_set();
	return lvl.has(*world_name) && m_placement_preview.apply(lvl.get(*world_name).state(), node);
}

void edt::scene_editor::sync_ecs_transforms_to_desc()
{
	if (write_live_transforms_into(m_state.world_descs)) {
		m_state.touch_descs();
	}
}

// The pose of a node a timeline plays or previews is rewritten every frame: it is not level data, the file keeps the node as
// authored. Such a node carries animated_trs (#1472 PR 3a, EPIC-83 section 9.1).
static bool is_posed_by_player(const entt::registry& reg, entt::entity node)
{
	return reg.all_of<scn::animated_trs>(node);
}

bool edt::scene_editor::write_live_transforms_into(std::vector<scn::world_desc>& worlds) const
{
	auto ctx_mgr = m_services.ctx_manager.lock();
	const std::string* world_name = m_state.active_world_name();
	if (!ctx_mgr || !m_state.has_active_world() || !world_name || m_state.active_world_idx >= static_cast<int>(worlds.size())) return false;

	auto& children = worlds[static_cast<std::size_t>(m_state.active_world_idx)].get_root().children;
	auto& reg = ctx_mgr->level_set().get(*world_name).state();
	reg.view<scn::node_id_component, scn::local_transform>().each(
		[&children, &reg](entt::entity entity, const scn::node_id_component& id, const scn::local_transform& lt) {
			if (id.path.empty() || is_posed_by_player(reg, entity)) return;
			// A node inside an instance is placed by its override records, not by the live transform.
			auto address = resolve_node_path(children, id.path);
			if (!address.owner || !address.target.empty()) return;
			write_live_transform(*address.owner, lt.local);
		});
	return true;
}

void edt::scene_editor::write_live_transform(prefab_node& node, const glm::mat4& local)
{
	const bool references_desc = std::ranges::any_of(node.components, [] (const auto& entry) { return entry.second.parent_desc.is_valid(); });
	if (references_desc && !node.has_transform) {
		return;
	}
	take_placement(node, local);
}

// ─── Desc tree helpers ───────────────────────────────────────────────────────

std::string edt::scene_editor::make_unique_key(const std::string& base_name) const
{
	const auto* world = m_state.active_world_desc();
	if (!world) return base_name;
	const auto& children = world->get_root().children;
	auto has_name = [&](const std::string& n) {
		for (const auto& c : children)
			if (c.name == n) return true;
		return false;
	};
	if (!has_name(base_name))
		return base_name;
	for (int i = 1; ; ++i) {
		// "Point light 2" for the second one; "Entity" keeps its file-like suffix.
		std::string candidate = base_name == "Entity" ? base_name + "_" + std::to_string(i) : base_name + " " + std::to_string(i + 1);
		if (!has_name(candidate))
			return candidate;
	}
}

edt::scene_editor::prefab_node* edt::scene_editor::find_node_by_id(
	std::vector<prefab_node>& nodes, uint64_t node_id)
{
	if (node_id == desc::invalid_node_id) return nullptr;
	for (auto& node : nodes) {
		if (node.node_id == node_id)
			return &node;
		if (auto* found = find_node_by_id(node.children, node_id))
			return found;
	}
	return nullptr;
}

bool edt::scene_editor::remove_node_by_id(
	std::vector<prefab_node>& nodes, uint64_t node_id)
{
	if (node_id == desc::invalid_node_id) return false;
	for (auto it = nodes.begin(); it != nodes.end(); ++it) {
		if (it->node_id == node_id) {
			nodes.erase(it);
			return true;
		}
		if (remove_node_by_id(it->children, node_id))
			return true;
	}
	return false;
}

std::vector<edt::scene_editor::prefab_node>* edt::scene_editor::find_parent_children(
	std::vector<prefab_node>& nodes, uint64_t node_id)
{
	if (node_id == desc::invalid_node_id) return nullptr;
	for (auto& node : nodes) {
		if (node.node_id == node_id)
			return &nodes;
		if (auto* p = find_parent_children(node.children, node_id))
			return p;
	}
	return nullptr;
}

edt::scene_editor::node_address edt::scene_editor::resolve_node_path(
	std::vector<prefab_node>& nodes, std::span<const uint64_t> path)
{
	node_address address;
	std::vector<prefab_node>* level = &nodes;
	for (std::size_t i = 0; i < path.size(); ++i) {
		auto it = std::ranges::find(*level, path[i], &prefab_node::node_id);
		if (it == level->end()) {
			if (address.owner)
				address.target.assign(path.begin() + static_cast<std::ptrdiff_t>(i), path.end());
			return address;
		}
		address.owner = &*it;
		level = &it->children;
	}
	return address;
}
