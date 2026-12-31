#include "edt_scene_hierarchy_panel.h"
#include <snk/scene/scn_camera_desc.h>
#include <snk/scene/scn_directional_light_desc.h>
#include <snk/scene/scn_local_lights.h>
#include <snk/scene/scn_mesh_node_desc.h>
#include <snk/scene/scn_skybox_desc.h>
#include <snk/scene/scn_bone_desc.h>
#include "edt_override_edit.h"
#include "edt_ui_probe_imgui.h"
#include "edt_ui_metrics.h"
#include <snk/gui/gui_theme.h>
#include <snk/gui/gui_ui_font.h>
#include <imgui.h>
#include <string>
#include <algorithm>
#include <cctype>
#include <format>
#include <cstring>
#include <utility>

namespace
{
	// What a node's name starts with to tell its type: an icon when the font has the icons, else the text of the
	// classic theme.
	struct type_mark {
		std::string icon;
		const char* text;
		const char* get() const { return gui::ui_font_has_icons() ? icon.c_str() : text; }
	};

	std::string spaced(const char* icon)
	{
		return std::string{ icon } + " ";
	}

	const type_mark k_camera_mark{ spaced(gui::icon::camera), "[C] " };
	const type_mark k_light_mark{ spaced(gui::icon::sun), "[L] " };
	const type_mark k_mesh_mark{ spaced(gui::icon::model), "[M] " };
	const type_mark k_skybox_mark{ spaced(gui::icon::skybox), "[S] " };
	const type_mark k_prefab_mark{ spaced(gui::icon::package), "[P] " };
	const type_mark k_bone_mark{ spaced(gui::icon::bone), "[B] " };

	using prefab_node = scn::prefab_desc::prefab_node;

	// How many ids at the start of `path` name nodes of the desc itself.
	std::size_t own_length(const prefab_node& root, const std::vector<uint64_t>& path)
	{
		const prefab_node* node = &root;
		std::size_t own = 0;
		for (; own < path.size(); ++own) {
			const auto child = std::ranges::find(node->children, path[own], &prefab_node::node_id);
			if (child == node->children.end()) break;
			node = &*child;
		}
		return own;
	}

	bool find_path_of_id(const std::vector<prefab_node>& nodes, uint64_t wanted, std::vector<uint64_t>& path)
	{
		for (const prefab_node& node : nodes) {
			path.push_back(node.node_id);
			if (node.node_id == wanted || find_path_of_id(node.children, wanted, path)) return true;
			path.pop_back();
		}
		return false;
	}
}

namespace edt
{
	scene_hierarchy_panel::scene_hierarchy_panel()
		: panel_base("scene_hierarchy", "Scene Hierarchy")
	{
	}

	void scene_hierarchy_panel::set_view_cache(std::shared_ptr<override_edit::view_cache> cache)
	{
		m_view_cache = std::move(cache);
	}

	void scene_hierarchy_panel::set_world_desc(scn::world_desc* desc)
	{
		m_world_desc    = desc;
		m_selected_node = nullptr;
		m_selected_owner = nullptr;
		m_selected_path.clear();
		m_selected_target.clear();
		m_rename_id     = 0;
		m_multi_selected.clear();
		m_last_clicked_flat_idx = -1;
	}

	void scene_hierarchy_panel::begin_rename(const scn::prefab_desc::prefab_node& node)
	{
		if (locked()) return;
		m_rename_id = node.node_id;
		m_rename_takes_focus = true;
		auto cp = std::format_to_n(m_rename_buf, sizeof(m_rename_buf) - 1, "{}", node.name);
		*cp.out = '\0';
	}

	void scene_hierarchy_panel::set_selected_node(scn::prefab_desc::prefab_node* node)
	{
		m_selected_node = node;
		m_selected_readonly = false;
		m_selected_owner = nullptr;
		m_selected_target.clear();
		m_selected_path.clear();
		if (node && m_world_desc) find_path(m_world_desc->get_root().children, node, m_selected_path);
		m_multi_selected.clear();
		m_last_clicked_flat_idx = -1;
	}

	bool scene_hierarchy_panel::select_path(const std::vector<uint64_t>& path, const std::vector<uint64_t>& target)
	{
		if (!m_world_desc || path.size() <= target.size()) return false;
		// The desc's own part of the path, then the ids inside the instance.
		const std::size_t own = path.size() - target.size();
		scn::prefab_desc::prefab_node* node = nullptr;
		auto* children = &m_world_desc->get_root().children;
		for (std::size_t i = 0; i < own; ++i) {
			const auto it = std::ranges::find(*children, path[i], &scn::prefab_desc::prefab_node::node_id);
			if (it == children->end()) return false;
			node = &*it;
			children = &node->children;
		}
		m_multi_selected.clear();
		m_last_clicked_flat_idx = -1;
		if (target.empty()) {
			m_selected_node = node;
			m_selected_readonly = false;
			notify_selected();
			return true;
		}
		if (!m_view_cache) return false;
		const auto base = m_view_cache->base(*node, target);
		if (!base || !base->has_value()) return false;
		m_instance_selection = **base;
		m_selected_node = &m_instance_selection;
		m_selected_readonly = true;
		m_selected_owner = node;
		m_selected_target = target;
		m_selected_path = path;
		if (m_on_node_selected) m_on_node_selected(m_selected_node);
		return true;
	}

	bool scene_hierarchy_panel::may_hold_instance(const scn::prefab_desc::prefab_node& node) const
	{
		if (get_referenced_prefab(node)) return true;
		// A prefab that is still loading (or did not load) is a reference that is not a desc yet: it may be an instance all the same.
		return std::ranges::any_of(node.components, [](const auto& entry) {
			return entry.second.parent_desc.is_valid() && !entry.second.parent_desc.is_ready();
		});
	}

	void scene_hierarchy_panel::select_paths(const std::vector<std::vector<uint64_t>>& paths, pick_op op)
	{
		if (!m_world_desc) return;
		std::vector<scn::prefab_desc::prefab_node*> found;
		for (const std::vector<uint64_t>& path : paths) {
			scn::prefab_desc::prefab_node* node = nullptr;
			auto* children = &m_world_desc->get_root().children;
			bool known = true;
			for (const uint64_t id : path) {
				const auto it = std::ranges::find(*children, id, &scn::prefab_desc::prefab_node::node_id);
				if (it == children->end()) {
					// The ids that are left lie inside a prefab instance: only its node may take them. Under a plain node an unknown id
					// means the path is not of this world.
					known = node && may_hold_instance(*node);
					break;
				}
				node = &*it;
				children = &node->children;
			}
			if (known && node && std::ranges::find(found, node) == found.end()) found.push_back(node);
		}
		std::vector<scn::prefab_desc::prefab_node*> now;
		if (m_multi_selected.size() > 1) {
			now.assign(m_multi_selected.begin(), m_multi_selected.end());
		} else if (m_selected_node && !m_selected_readonly) {
			now.push_back(m_selected_node);
		}
		std::vector<scn::prefab_desc::prefab_node*> result;
		switch (op) {
		case pick_op::replace:
			result = found;
			break;
		case pick_op::add:
			result = now;
			for (auto* node : found) {
				if (std::ranges::find(result, node) == result.end()) result.push_back(node);
			}
			break;
		case pick_op::remove:
			for (auto* node : now) {
				if (std::ranges::find(found, node) == found.end()) result.push_back(node);
			}
			break;
		}
		const auto same_nodes = [](std::vector<scn::prefab_desc::prefab_node*> a, std::vector<scn::prefab_desc::prefab_node*> b) {
			std::ranges::sort(a);
			std::ranges::sort(b);
			return a == b;
		};
		scn::prefab_desc::prefab_node* primary_now = result.empty() ? nullptr : result.front();
		for (auto* node : found) {
			if (std::ranges::find(result, node) != result.end()) primary_now = node;
		}
		// Nothing to announce when the same nodes stay selected with the same primary one (a selection of a node inside an instance, which
		// is read-only, counts as none: add and remove drop it, as the click on another node does).
		if (!m_selected_readonly && same_nodes(result, now) && (op != pick_op::replace || primary_now == m_selected_node)) return;
		m_last_clicked_flat_idx = -1;
		m_multi_selected.clear();
		m_selected_readonly = false;
		if (result.empty()) {
			m_selected_node = nullptr;
		} else {
			m_selected_node = primary_now;
			if (result.size() > 1) m_multi_selected.insert(result.begin(), result.end());
		}
		notify_selected();
	}

	std::vector<uint64_t> scene_hierarchy_panel::selected_node_ids() const
	{
		std::vector<uint64_t> out;
		if (m_multi_selected.size() > 1) {
			for (const auto* node : m_multi_selected) out.push_back(node->node_id);
		} else if (m_selected_node && !m_selected_readonly) {
			out.push_back(m_selected_node->node_id);
		}
		std::ranges::sort(out);
		return out;
	}

	scene_hierarchy_panel::kept_selection scene_hierarchy_panel::keep_selection() const
	{
		kept_selection kept;
		if (!m_selected_node || !m_world_desc) return kept;
		kept.primary = m_selected_path;
		kept.own = m_selected_path.size() - m_selected_target.size();
		if (m_multi_selected.size() < 2) return kept;
		std::vector<uint64_t> path;
		const auto collect = [&](const auto& self, const std::vector<scn::prefab_desc::prefab_node>& nodes) -> void {
			for (const auto& node : nodes) {
				path.push_back(node.node_id);
				if (m_multi_selected.contains(const_cast<scn::prefab_desc::prefab_node*>(&node))) kept.several.push_back(path);
				self(self, node.children);
				path.pop_back();
			}
		};
		collect(collect, m_world_desc->get_root().children);
		return kept;
	}

	std::vector<uint64_t> scene_hierarchy_panel::path_now(const std::vector<uint64_t>& path, std::size_t own) const
	{
		const auto& root = m_world_desc->get_root();
		if (own == 0 || own > path.size() || own_length(root, path) >= own) return path;
		std::vector<uint64_t> moved;
		if (!find_path_of_id(root.children, path[own - 1], moved)) return path;
		moved.insert(moved.end(), path.begin() + static_cast<std::ptrdiff_t>(own), path.end());
		return moved;
	}

	bool scene_hierarchy_panel::restore_selection(const kept_selection& kept)
	{
		if (!m_world_desc || kept.primary.empty()) return false;
		const auto& root = m_world_desc->get_root();
		const std::vector<uint64_t> primary = path_now(kept.primary, kept.own);
		std::vector<std::vector<uint64_t>> left;
		for (const std::vector<uint64_t>& path : kept.several) {
			std::vector<uint64_t> now = path_now(path, path.size());
			if (own_length(root, now) == now.size()) left.push_back(std::move(now));
		}
		if (left.size() > 1) {
			if (const auto shown = std::ranges::find(left, primary); shown != left.end()) std::rotate(shown, shown + 1, left.end());
			select_paths(left, pick_op::replace);
			return true;
		}
		// The split is made anew: a node may have gone into an instance since (a prefab made from its parent), or come out of one.
		const std::size_t own = own_length(root, primary);
		if (own > 0 && select_path(primary, { primary.begin() + static_cast<std::ptrdiff_t>(own), primary.end() })) return true;
		return left.size() == 1 && select_path(left.front(), {});
	}

	void scene_hierarchy_panel::set_on_node_selected(std::function<void(scn::prefab_desc::prefab_node*)> cb)
	{
		m_on_node_selected = std::move(cb);
	}

	void scene_hierarchy_panel::set_on_delete_node(std::function<void(uint64_t)> cb)
	{
		m_on_delete_node = std::move(cb);
	}

	void scene_hierarchy_panel::set_on_delete_nodes(std::function<void(const std::vector<uint64_t>&)> cb)
	{
		m_on_delete_nodes = std::move(cb);
	}

	void scene_hierarchy_panel::set_on_create_node(std::function<void(const std::string&)> cb)
	{
		m_on_create_node = std::move(cb);
	}

	void scene_hierarchy_panel::set_on_rename_node(std::function<void(const std::string&, const std::string&)> cb)
	{
		m_on_rename_node = std::move(cb);
	}

	void scene_hierarchy_panel::set_on_duplicate_node(std::function<void(uint64_t)> cb)
	{
		m_on_duplicate_node = std::move(cb);
	}

	void scene_hierarchy_panel::set_on_duplicate_nodes(std::function<void(const std::vector<uint64_t>&)> cb)
	{
		m_on_duplicate_nodes = std::move(cb);
	}

	void scene_hierarchy_panel::set_on_reparent_node(std::function<void(uint64_t, uint64_t, int)> cb)
	{
		m_on_reparent_node = std::move(cb);
	}

	void scene_hierarchy_panel::set_world_names(std::vector<std::string> names, int active_idx)
	{
		bool changed = (m_world_idx != active_idx) || (m_world_names != names);
		m_world_names = std::move(names);
		m_world_idx   = active_idx;
		if (changed)
			m_force_tab_switch = true;
	}

	// ─── helpers ──────────────────────────────────────────────────────────────

	bool scene_hierarchy_panel::node_matches_filter(const scn::prefab_desc::prefab_node& node, const std::string& lower_filter) const
	{
		std::string lower_name = node.name;
		std::transform(lower_name.begin(), lower_name.end(), lower_name.begin(), ::tolower);
		if (lower_name.find(lower_filter) != std::string::npos)
			return true;
		for (const auto& child : node.children)
			if (node_matches_filter(child, lower_filter)) return true;
		return false;
	}

	const char* scene_hierarchy_panel::get_type_prefix(const scn::prefab_desc::prefab_node& node) const
	{
		if (node.components.count(std::string(scn::camera_desc::__type)))             return k_camera_mark.get();
		for (const std::string_view light : { scn::directional_light_desc::__type, scn::point_light_desc::__type, scn::spot_light_desc::__type }) {
			if (node.components.count(std::string(light))) return k_light_mark.get();
		}
		if (node.components.count(std::string(scn::mesh_node_desc::__type)))          return k_mesh_mark.get();
		if (node.components.count(std::string(scn::skybox_desc::__type)))             return k_skybox_mark.get();
		if (get_referenced_prefab(node))                                              return k_prefab_mark.get();
		return "";
	}

	const scn::prefab_desc* scene_hierarchy_panel::get_referenced_prefab(const scn::prefab_desc::prefab_node& node) const
	{
		for (const auto& [key, comp] : node.components) {
			if (!comp.parent_desc.is_valid() || !comp.parent_desc.is_ready()) continue;
			if (comp.parent_desc->get_type() == scn::prefab_desc::__type) {
				auto ptr = comp.parent_desc.get();
				if (ptr) return static_cast<const scn::prefab_desc*>(ptr.get());
			}
		}
		return nullptr;
	}

	bool scene_hierarchy_panel::find_path(
		const std::vector<scn::prefab_desc::prefab_node>& nodes, const scn::prefab_desc::prefab_node* wanted, std::vector<uint64_t>& path) const
	{
		for (const auto& node : nodes) {
			path.push_back(node.node_id);
			if (&node == wanted || find_path(node.children, wanted, path))
				return true;
			path.pop_back();
		}
		return false;
	}

	void scene_hierarchy_panel::notify_selected()
	{
		if (!m_selected_readonly) {
			m_selected_owner = nullptr;
			m_selected_target.clear();
			m_selected_path.clear();
			if (m_selected_node && m_world_desc)
				find_path(m_world_desc->get_root().children, m_selected_node, m_selected_path);
		}
		if (m_on_node_selected) m_on_node_selected(m_selected_node);
	}

	void scene_hierarchy_panel::draw_instance_children(scn::prefab_desc::prefab_node& owner, std::vector<uint64_t>& target)
	{
		constexpr std::size_t max_listed_depth = 16; // a prefab that instantiates itself must not unfold forever
		if (!m_view_cache || target.size() >= max_listed_depth) return;

		// The same composed expansion the inspector edits against: intermediate removes / add_nodes are in it.
		// Held for the loop: a click below invalidates the cache, the listing being drawn must outlive that.
		const auto kids = m_view_cache->children(owner, target);
		for (const auto& kid : *kids) {
			const auto& child = kid.node;
			// The owner's own children are drawn by draw_node already.
			if (target.empty() && std::ranges::any_of(owner.children, [&] (const auto& own) { return own.node_id == child.node_id; }))
				continue;

			ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanFullWidth | ImGuiTreeNodeFlags_OpenOnArrow;
			if (!kid.has_children) flags |= ImGuiTreeNodeFlags_Leaf;

			target.push_back(child.node_id);

			// Highlight if this node of the instantiated prefab is selected
			if (m_selected_readonly && m_selected_owner == &owner && m_selected_target == target)
				flags |= ImGuiTreeNodeFlags_Selected;

			const char* prefix = "";
			if (child.components.count(std::string(scn::mesh_node_desc::__type)))   prefix = k_mesh_mark.get();
			else if (child.components.count(std::string(scn::bone_desc::__type)))   prefix = k_bone_mark.get();
			else if (child.components.count(std::string(scn::camera_desc::__type))) prefix = k_camera_mark.get();

			ImGui::PushStyleColor(ImGuiCol_Text, colors().text_secondary);
			std::string id = std::format("{}{}###prefab_{:x}", prefix, child.name, child.node_id);
			const float arrow_x = ImGui::GetCursorScreenPos().x;
			bool opened = ImGui::TreeNodeEx(id.c_str(), flags);
			ImGui::PopStyleColor();
			probe_last_item(m_ui_probe.get(), "hierarchy", child.name);
			if (kid.has_children) probe_tree_arrow(m_ui_probe.get(), "hierarchy_toggle", child.name, arrow_x);

			// A click selects the node; its edits become override records on the instance
			if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen()) {
				m_multi_selected.clear();
				// A copy: the cached listing is dropped on the next edit, the selection outlives it.
				m_instance_selection = child;
				m_selected_node = &m_instance_selection;
				m_selected_readonly = true;
				m_selected_owner = &owner;
				m_selected_target = target;
				m_selected_path.clear();
				find_path(m_world_desc->get_root().children, &owner, m_selected_path);
				m_selected_path.insert(m_selected_path.end(), target.begin(), target.end());
				if (m_on_node_selected) m_on_node_selected(m_selected_node);
			}

			if (opened) {
				draw_instance_children(owner, target);
				ImGui::TreePop();
			}
			target.pop_back();
		}
	}

	void scene_hierarchy_panel::collect_flat_order(const std::vector<scn::prefab_desc::prefab_node>& nodes, const std::string& lower_filter)
	{
		for (const auto& node : nodes) {
			const bool filter_active = !lower_filter.empty();
			if (filter_active && !node_matches_filter(node, lower_filter))
				continue;
			m_flat_visible_nodes.push_back(const_cast<scn::prefab_desc::prefab_node*>(&node));
			collect_flat_order(node.children, lower_filter);
		}
	}

	void scene_hierarchy_panel::delete_selected()
	{
		if (m_multi_selected.size() > 1) {
			std::vector<uint64_t> ids;
			ids.reserve(m_multi_selected.size());
			for (auto* n : m_multi_selected)
				ids.push_back(n->node_id);
			if (m_on_delete_nodes) m_on_delete_nodes(ids);
		} else if (m_selected_node) {
			if (m_on_delete_node) m_on_delete_node(m_selected_node->node_id);
		}
	}

	void scene_hierarchy_panel::duplicate_selected()
	{
		if (m_multi_selected.size() > 1) {
			std::vector<uint64_t> ids;
			ids.reserve(m_multi_selected.size());
			for (auto* n : m_multi_selected)
				ids.push_back(n->node_id);
			if (m_on_duplicate_nodes) m_on_duplicate_nodes(ids);
		} else if (m_selected_node) {
			if (m_on_duplicate_node) m_on_duplicate_node(m_selected_node->node_id);
		}
	}

	// ─── rendering ────────────────────────────────────────────────────────────

	void scene_hierarchy_panel::draw_world_tabs()
	{
		if (m_world_names.empty())
			return;

		ImGuiTabBarFlags bar_flags = ImGuiTabBarFlags_FittingPolicyScroll | ImGuiTabBarFlags_TabListPopupButton;
		if (ImGui::BeginTabBar("##world_tabs", bar_flags)) {
			for (int i = 0; i < (int)m_world_names.size(); ++i) {
				ImGuiTabItemFlags flags = ImGuiTabItemFlags_None;
				if (m_force_tab_switch && i == m_world_idx)
					flags |= ImGuiTabItemFlags_SetSelected;

				const bool tab_open = ImGui::BeginTabItem(m_world_names[i].c_str(), nullptr, flags);
				// A tab that is not selected returns false, but its rectangle is valid.
				probe_last_item(m_ui_probe.get(), "hierarchy_tabs", m_world_names[i]);
				if (tab_open) {
					if (i != m_world_idx) {
						m_world_idx     = i;
						m_selected_node = nullptr;
						m_selected_owner = nullptr;
						m_selected_path.clear();
						m_selected_target.clear();
						m_rename_id     = 0;
						m_multi_selected.clear();
						m_last_clicked_flat_idx = -1;
						if (m_on_world_changed) m_on_world_changed(i);
					}
					ImGui::EndTabItem();
				}
			}

			ImGui::BeginDisabled(locked());
			const bool plus_clicked =
				ImGui::TabItemButton("+", ImGuiTabItemFlags_Trailing | ImGuiTabItemFlags_NoTooltip);
			probe_last_item(m_ui_probe.get(), "hierarchy_tabs", "+");
			if (plus_clicked) {
				m_new_world_buf[0] = '\0';
				ImGui::OpenPopup("##new_world_popup");
			}
			ImGui::EndDisabled();

			draw_new_world_popup();

			ImGui::EndTabBar();
		}

		m_force_tab_switch = false;
	}

	void scene_hierarchy_panel::draw_new_world_popup()
	{
		ImGui::SetNextWindowSize(ImVec2(em(280.f), 0), ImGuiCond_Always);
		if (ImGui::BeginPopup("##new_world_popup")) {
			ImGui::TextUnformatted("New world name:");
			ImGui::SetNextItemWidth(-1.f);
			if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
			bool confirm = ImGui::InputText("##new_world_name", m_new_world_buf, sizeof(m_new_world_buf),
				ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);

			const bool valid = m_new_world_buf[0] != '\0';
			if (!valid) ImGui::BeginDisabled();
			if (ImGui::Button("Create", ImVec2(-1, 0)) || (confirm && valid)) {
				if (m_on_create_world) m_on_create_world(m_new_world_buf);
				ImGui::CloseCurrentPopup();
			}
			if (!valid) ImGui::EndDisabled();
			ImGui::EndPopup();
		}
	}

	void scene_hierarchy_panel::on_hidden()
	{
		const ui_probe::scoped_pass probe_pass(m_ui_probe.get(), {"hierarchy", "hierarchy_toggle", "hierarchy_tabs", "hierarchy_menu"});
	}

	void scene_hierarchy_panel::on_render()
	{
		const ui_probe::scoped_pass probe_pass(m_ui_probe.get(), {"hierarchy", "hierarchy_toggle", "hierarchy_tabs", "hierarchy_menu"});
		const bool edits_locked = locked();
		if (edits_locked) {
			ImGui::TextDisabled("Stop Play to edit");
			m_rename_id = 0;
		}
		if (!m_world_names.empty()) {
			draw_world_tabs();
			ImGui::Separator();
		} else {
			// Without worlds there are no tabs, so this is the only way to get one.
			ImGui::TextDisabled("This level has no worlds");
			ImGui::BeginDisabled(edits_locked);
			if (ImGui::Button("+ New World")) {
				m_new_world_buf[0] = '\0';
				ImGui::OpenPopup("##new_world_popup");
			}
			ImGui::EndDisabled();
			draw_new_world_popup();
			ImGui::Separator();
		}

		// Filter bar
		ImGui::SetNextItemWidth(-1.f);
		ImGui::InputTextWithHint("##filter", "Filter by name...", m_filter, sizeof(m_filter));

		// New root node button
		ImGui::BeginDisabled(!m_world_desc || edits_locked);
		if (ImGui::Button("+ New Entity"))
			ImGui::OpenPopup("##new_entity_type");
		probe_last_item(m_ui_probe.get(), "hierarchy_menu", "+ New Entity");
		ImGui::EndDisabled();

		if (ImGui::BeginPopup("##new_entity_type")) {
			struct { const char* label; std::string_view type; } types[] = {
				{ "Empty",             "Empty"                            },
				{ "Camera",            scn::camera_desc::__type           },
				{ "Directional Light", scn::directional_light_desc::__type},
				{ "Point Light",       scn::point_light_desc::__type      },
				{ "Spot Light",        scn::spot_light_desc::__type       },
				{ "Skybox",            scn::skybox_desc::__type           },
				{ "Prefab",            scn::prefab_desc::__type           },
			};
			for (const auto& t : types) {
				if (ImGui::MenuItem(t.label)) {
					if (m_on_create_node) m_on_create_node(std::string(t.type));
				}
				probe_last_item(m_ui_probe.get(), "hierarchy_menu", t.label);
			}
			const bool effects_open = ImGui::BeginMenu("Effects", static_cast<bool>(m_on_add_effect));
			// An open menu has drawn its own window by now: the last item is still the row.
			if (!effects_open) probe_last_item(m_ui_probe.get(), "hierarchy_menu", "Effects");
			if (effects_open) {
				struct { const char* label; std::string_view file; } effects[] = {
					{ "Sparks",   "engine://particles/sparks.prefab.desc"   },
					{ "Smoke",    "engine://particles/smoke.prefab.desc"    },
					{ "Firework", "engine://particles/firework.prefab.desc" },
				};
				for (const auto& effect : effects) {
					if (ImGui::MenuItem(effect.label)) m_on_add_effect(res::tag{ effect.file }, effect.label);
					probe_last_item(m_ui_probe.get(), "hierarchy_menu", effect.label);
				}
				ImGui::EndMenu();
			}
			ImGui::Separator();
			m_shape_menu.draw_menu({}, [this](const shape_request& request) { m_pending_shape = request; }, m_ui_probe.get());
			ImGui::EndPopup();
		}
		m_shape_menu.draw_dialog(colors(), [this](const shape_request& request) { m_pending_shape = request; });

		ImGui::Separator();

		if (!m_world_desc) {
			m_shape_menu.reset();
			m_pending_shape.reset();
			return;
		}

		std::string lower_filter = m_filter;
		std::transform(lower_filter.begin(), lower_filter.end(), lower_filter.begin(), ::tolower);

		// Rebuild flat visible order for shift-select
		m_flat_visible_nodes.clear();
		collect_flat_order(m_world_desc->get_root().children, lower_filter);

		// Delete key shortcut
		if (!edits_locked && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
			ImGui::IsKeyPressed(ImGuiKey_Delete) &&
			((m_selected_node && !m_selected_readonly) || m_multi_selected.size() > 1))
		{
			delete_selected();
			return;
		}

		auto& children = m_world_desc->get_root().children;
		int flat_index = 0;
		const uint64_t renamed_before = m_rename_id;
		m_rename_seen = false;
		for (int i = 0; i < (int)children.size(); ++i)
			draw_node(children[i], lower_filter, flat_index);
		// The node went away (an agent's edit, an undo) or out of sight: no rename may land on another one. One that began in
		// this very pass (the row's menu, a double click) has its field from the next frame on.
		if (!m_rename_seen && m_rename_id == renamed_before) m_rename_id = 0;

		// ── drop on empty area → move to root ────────────────────────────
		ImVec2 avail = ImGui::GetContentRegionAvail();
		if (!edits_locked && avail.y > 0.f) {
			ImGui::InvisibleButton("##root_drop_area", ImVec2(-1.f, avail.y));
			if (ImGui::BeginDragDropTarget()) {
				if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("HIERARCHY_NODE")) {
					uint64_t dragged_id = 0;
					std::memcpy(&dragged_id, payload->Data, sizeof(dragged_id));
					// parent id 0 = root
					if (m_on_reparent_node) m_on_reparent_node(dragged_id, 0, -1);
				}
				ImGui::EndDragDropTarget();
			}
		}

		m_prefab_window.draw(colors());

		if (const auto edit = std::exchange(m_pending_edit, nullptr)) edit();
		if (m_pending_shape) {
			const shape_request request = std::move(*m_pending_shape);
			m_pending_shape.reset();
			if (m_on_add_shape) m_on_add_shape(request);
		}
	}

	void scene_hierarchy_panel::draw_node(scn::prefab_desc::prefab_node& node, const std::string& lower_filter, int& flat_index)
	{
		// ── filter ──────────────────────────────────────────────────────────
		const bool filter_active = !lower_filter.empty();
		if (filter_active && !node_matches_filter(node, lower_filter))
			return;

		const int my_flat_index = flat_index++;

		const char* prefix = get_type_prefix(node);

		// "###": the ID is the node id alone, so a new icon, name or agent mark keeps the node's open state.
		const bool by_agent = m_agent_marked && m_agent_marked(node.node_id);
		char id_buf[512];
		auto id_result = std::format_to_n(id_buf, sizeof(id_buf) - 1, "{0}{1}{2}###{3:x}", prefix, node.name,
			by_agent ? " (agent)" : "", node.node_id);
		*id_result.out = '\0';

		// ── inline rename ────────────────────────────────────────────────────
		if (m_rename_id != 0 && node.node_id == m_rename_id) {
			m_rename_seen = true;
			char rename_id[512];
			auto rn_result = std::format_to_n(rename_id, sizeof(rename_id) - 1, "##rename##{:x}", node.node_id);
			*rn_result.out = '\0';
			// Until the field has it: the menu the rename came from may still be closing.
			if (m_rename_takes_focus) ImGui::SetKeyboardFocusHere();
			if (ImGui::InputText(rename_id, m_rename_buf, sizeof(m_rename_buf),
				ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll))
			{
				if (m_rename_buf[0] != '\0' && node.name != m_rename_buf) {
					std::string old_name = node.name;
					node.name = m_rename_buf;
					if (m_on_rename_node) m_on_rename_node(old_name, node.name);
				}
				m_rename_id = 0;
			}
			if (ImGui::IsItemActive()) m_rename_takes_focus = false;
			if (ImGui::IsItemDeactivated())
				m_rename_id = 0;
			return;
		}

		// ── tree node ────────────────────────────────────────────────────────
		const scn::prefab_desc* ref_prefab = get_referenced_prefab(node);
		const bool has_children = !node.children.empty() || ref_prefab;
		ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_SpanFullWidth | ImGuiTreeNodeFlags_OpenOnArrow;
		if (!has_children) flags |= ImGuiTreeNodeFlags_Leaf;

		const bool is_primary   = (&node == m_selected_node);
		const bool is_in_multi  = m_multi_selected.count(&node) > 0;
		if (is_primary || is_in_multi) flags |= ImGuiTreeNodeFlags_Selected;

		// Auto-expand parents when filter is active so matching children are visible
		if (filter_active && has_children)
			ImGui::SetNextItemOpen(true, ImGuiCond_Always);

		const float arrow_x = ImGui::GetCursorScreenPos().x;
		const bool opened = ImGui::TreeNodeEx(id_buf, flags);
		probe_last_item(m_ui_probe.get(), "hierarchy", node.name);
		if (has_children) probe_tree_arrow(m_ui_probe.get(), "hierarchy_toggle", node.name, arrow_x);
		if (by_agent && ImGui::IsItemHovered()) ImGui::SetTooltip("Changed by an agent (not saved or accepted yet)");

		// ── selection ───────────────────────────────────────────────────────
		if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen()) {
			const bool ctrl_held  = ImGui::GetIO().KeyCtrl;
			const bool shift_held = ImGui::GetIO().KeyShift;

			if (ctrl_held) {
				// Ctrl+Click: toggle node in multi-selection
				if (m_multi_selected.count(&node)) {
					m_multi_selected.erase(&node);
					// If we removed the primary, pick another or clear
					if (&node == m_selected_node) {
						m_selected_node = m_multi_selected.empty() ? nullptr : *m_multi_selected.begin();
						notify_selected();
					}
				} else {
					// Add current primary to multi_selected first
					if (m_selected_node && m_multi_selected.empty())
						m_multi_selected.insert(m_selected_node);
					m_multi_selected.insert(&node);
					m_selected_node = &node;
					m_selected_readonly = false;
					notify_selected();
				}
				m_last_clicked_flat_idx = my_flat_index;
			} else if (shift_held && m_last_clicked_flat_idx >= 0) {
				// Shift+Click: select range in flat visible order
				m_multi_selected.clear();
				const int from = std::min(m_last_clicked_flat_idx, my_flat_index);
				const int to   = std::max(m_last_clicked_flat_idx, my_flat_index);
				for (int i = from; i <= to && i < (int)m_flat_visible_nodes.size(); ++i)
					m_multi_selected.insert(m_flat_visible_nodes[i]);
				m_selected_node = &node;
				m_selected_readonly = false;
				notify_selected();
			} else {
				// Plain click: single selection
				m_multi_selected.clear();
				m_selected_node = &node;
				m_selected_readonly = false;
				m_last_clicked_flat_idx = my_flat_index;
				notify_selected();
			}
		}

		// ── drag source ─────────────────────────────────────────────────────
		const bool edits_locked = locked();
		if (!edits_locked && ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceAllowNullID)) {
			ImGui::SetDragDropPayload("HIERARCHY_NODE", &node.node_id, sizeof(node.node_id));
			ImGui::TextUnformatted(node.name.c_str());
			ImGui::EndDragDropSource();
		}

		// ── drop target: position-based (top edge = insert before, middle = make child, bottom edge = insert after)
		if (!edits_locked && ImGui::BeginDragDropTarget()) {
			// Draw visual hint based on mouse position
			ImVec2 item_min = ImGui::GetItemRectMin();
			ImVec2 item_max = ImGui::GetItemRectMax();
			float item_h = item_max.y - item_min.y;
			float mouse_y = ImGui::GetMousePos().y - item_min.y;
			float fraction = (item_h > 0.f) ? (mouse_y / item_h) : 0.5f;

			ImDrawList* draw_list = ImGui::GetWindowDrawList();
			const ImU32 line_col = ImGui::GetColorU32(ImGuiCol_CheckMark, 0.8f);
			float line_thickness = 2.0f;

			if (fraction < 0.25f) {
				// Line above
				draw_list->AddLine(ImVec2(item_min.x, item_min.y), ImVec2(item_max.x, item_min.y), line_col, line_thickness);
			} else if (fraction > 0.75f) {
				// Line below
				draw_list->AddLine(ImVec2(item_min.x, item_max.y), ImVec2(item_max.x, item_max.y), line_col, line_thickness);
			} else {
				// Highlight rect (make child)
				draw_list->AddRect(item_min, item_max, line_col, 0.f, 0, line_thickness);
			}

			if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("HIERARCHY_NODE")) {
				uint64_t dragged_id = 0;
				std::memcpy(&dragged_id, payload->Data, sizeof(dragged_id));
				if (dragged_id != node.node_id) {
					const int place = fraction < 0.25f ? 0 : fraction > 0.75f ? 1 : -1;
					m_pending_edit = [this, dragged_id, target_id = node.node_id, place] {
						if (m_on_reparent_node) m_on_reparent_node(dragged_id, target_id, place);
					};
				}
			}
			ImGui::EndDragDropTarget();
		}

		// ── double-click to rename ───────────────────────────────────────────
		if (!edits_locked && ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
			begin_rename(node);
		}

		// ── context menu ─────────────────────────────────────────────────────
		if (!edits_locked && ImGui::BeginPopupContextItem()) {
			const bool multi_mode = m_multi_selected.size() > 1;

			if (!multi_mode) {
				if (ImGui::MenuItem("Rename")) {
					begin_rename(node);
				}
				probe_last_item(m_ui_probe.get(), "hierarchy_menu", "Rename");
				std::vector<uint64_t> node_path;
				if (m_world_desc && find_path(m_world_desc->get_root().children, &node, node_path)) {
					m_shape_menu.draw_menu(node_path, [this](const shape_request& request) { m_pending_shape = request; }, m_ui_probe.get());
					if (m_create_prefab && ImGui::MenuItem("Create Prefab from Node...")) {
						m_prefab_window.open("prefabs", node.name, m_check_prefab,
							[this, node_path](const std::string& folder, const std::string& name) { return m_create_prefab(node_path, folder, name); });
					}
				}
			}

			const char* const duplicate = multi_mode ? "Duplicate Selection" : "Duplicate";
			if (ImGui::MenuItem(duplicate)) {
				m_pending_edit = [this, multi_mode, id = node.node_id] {
					if (multi_mode) duplicate_selected();
					else if (m_on_duplicate_node) m_on_duplicate_node(id);
				};
			}
			probe_last_item(m_ui_probe.get(), "hierarchy_menu", duplicate);

			ImGui::Separator();

			const char* const remove = multi_mode ? "Delete Selection" : "Delete";
			if (ImGui::MenuItem(remove)) {
				m_pending_edit = [this, multi_mode, id = node.node_id] {
					if (multi_mode) delete_selected();
					else if (m_on_delete_node) m_on_delete_node(id);
				};
			}
			probe_last_item(m_ui_probe.get(), "hierarchy_menu", remove);

			ImGui::EndPopup();
		}

		// ── children ─────────────────────────────────────────────────────────
		if (opened) {
			for (auto& child : node.children)
				draw_node(child, lower_filter, flat_index);
			// Show the instantiated nodes as read-only (their edits become override records)
			if (ref_prefab) {
				std::vector<uint64_t> target;
				draw_instance_children(node, target);
			}
			ImGui::TreePop();
		}
	}
}
