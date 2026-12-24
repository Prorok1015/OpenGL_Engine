#include "edt_inspector_target.h"
#include "edt_inspector_panel.h"
#include "edt_override_edit.h"
#include "edt_prefab_document.h"
#include "edt_scene_document.h"
#include <format>
#include <string>

bool edt::route_node_changed(const inspector_target& target, prefab_document* open_prefab, scene_document& level)
{
	if (target.is_prefab()) {
		if (!open_prefab || open_prefab->id() != target.prefab()) return false;
		const scn::prefab_desc::prefab_node* node = open_prefab->working_node(target.path());
		return open_prefab->notify_edited(node && !node->name.empty() ? std::format("Edit {}", node->name) : std::string("Edit node"));
	}
	level.commit("Edit node");
	return true;
}

std::optional<edt::prefab_material_request> edt::prefab_material_request_of(const inspector_target& shown, std::vector<std::uint64_t> target,
	std::string component, std::string& why)
{
	if (!shown.is_prefab() || shown.target().empty()) {
		why = "the Inspector shows no node inside an instance of the prefab";
		return std::nullopt;
	}
	if (target != shown.target()) {
		why = "the Inspector's node changed: pick the node again";
		return std::nullopt;
	}
	prefab_material_request request;
	request.prefab = shown.prefab();
	request.site.instance = shown.path();
	request.site.target = std::move(target);
	request.site.component = std::move(component);
	return request;
}

bool edt::prefab_inspector_handover::select(prefab_document& prefab, std::vector<std::uint64_t> path, std::vector<std::uint64_t> target,
	const scn::prefab_desc::prefab_node* listed, std::shared_ptr<override_edit::view_cache> prefab_view)
{
	m_shown.select_prefab(prefab.id(), std::move(path), prefab.working_replaced(), std::move(target));
	m_listed = listed ? *listed : scn::prefab_desc::prefab_node{};
	if (prefab_view && m_inspector.view_cache() != prefab_view) {
		if (!m_lent) m_level_view = m_inspector.view_cache();
		m_lent = std::move(prefab_view);
		m_inspector.set_view_cache(m_lent);
	}
	if (m_shown.target().empty()) {
		m_inspector.set_selected_node(prefab.working_node(m_shown.path()));
		return true;
	}
	return retarget(prefab);
}

bool edt::prefab_inspector_handover::retarget(prefab_document& prefab)
{
	scn::prefab_desc::prefab_node* node = prefab.working_node(m_shown.path());
	if (!node) return false;
	if (m_shown.target().empty()) {
		m_inspector.set_selected_node(node);
		return true;
	}
	m_inspector.set_selected_node(&m_listed, true);
	m_inspector.set_override_target(node, m_shown.target());
	return true;
}

bool edt::prefab_inspector_handover::follow(prefab_document& prefab)
{
	if (!m_shown.is_prefab() || prefab.id() != m_shown.prefab() || prefab.working_replaced() == m_shown.replaced()) return true;
	m_shown.set_replaced(prefab.working_replaced());
	const scn::prefab_desc::prefab_node* node = prefab.working_node(m_shown.path());
	if (node && !m_shown.target().empty() && m_lent) {
		const auto listed = m_lent->base(*node, m_shown.target());
		if (!listed->has_value()) return false;
		m_listed = **listed;
	}
	return retarget(prefab);
}

void edt::prefab_inspector_handover::release(bool blank)
{
	if (!m_shown.is_prefab()) return;
	// A drag or a typed value that has not committed yet belongs to the prefab: route it while the target still says so.
	m_inspector.flush_pending_commit();
	m_shown.reset();
	if (blank) m_inspector.set_selected_node(nullptr);
	if (m_lent && m_inspector.view_cache() == m_lent) m_inspector.set_view_cache(std::move(m_level_view));
	m_lent.reset();
	m_level_view.reset();
	m_listed = scn::prefab_desc::prefab_node{};
}
