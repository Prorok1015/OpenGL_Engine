#include "edt_inspector_target.h"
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
