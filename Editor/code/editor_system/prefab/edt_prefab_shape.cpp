#include "edt_prefab_shape.h"
#include "edt_prefab_document.h"
#include "edt_shape_parameters.h"
#include <algorithm>
#include <format>
#include <optional>

namespace json = boost::json;

namespace edt
{
	namespace
	{
		template <class Node>
		Node* node_at(Node& root, const std::vector<std::uint64_t>& path)
		{
			Node* node = &root;
			for (const std::uint64_t id : path) {
				const auto found = std::ranges::find(node->children, id, &scn::prefab_desc::prefab_node::node_id);
				if (found == node->children.end()) return nullptr;
				node = &*found;
			}
			return node;
		}

		std::string created_shape_node(action_registry& actions, const json::object& args, std::optional<scn::prefab_desc::prefab_node>& node)
		{
			const cmd::result created = actions.invoke("shape.create", args);
			if (!created.ok) return std::format("shape.create: {} ({})", created.error, created.code);
			const json::object* made = created.value.if_object();
			std::optional<json::object> fields = made ? mesh::mesh_fields_of_created(*made) : std::nullopt;
			if (!fields) return "shape.create returned no mesh range";
			(*fields)["material"] = mesh::k_default_shape_material;
			node = mesh::mesh_node(args.at("name").as_string(), *fields);
			return {};
		}
	}

	std::string prefab_rebuild_blocker(const prefab_document& prefab)
	{
		if (!prefab.working()) return "the prefab is closed";
		if (prefab.edits_locked()) return "Play is running";
		return prefab.apply_blocker();
	}

	rebuild_report rebuild_shape(action_registry& actions, prefab_document* prefab, const json::object& arguments, std::string_view geometry)
	{
		rebuild_report report;
		const cmd::result done = actions.invoke("shape.rebuild", arguments);
		if (!done.ok) {
			report.error = std::format("shape.rebuild: {} ({})", done.error, done.code);
			return report;
		}
		const json::object* answer = done.value.if_object();
		if (const json::value* refused = answer ? answer->if_contains("scene_update") : nullptr; refused && refused->is_string()) {
			report.notes.push_back(std::format("The open level's nodes were not updated: {}", std::string(refused->as_string())));
		}
		const std::optional<json::object> range = answer ? mesh::range_of_rebuilt(*answer) : std::nullopt;
		if (!prefab || !prefab->working() || !range) return report;

		const std::size_t stale = mesh::count_stale_shape_nodes(prefab->working()->get_root(), geometry, *range);
		if (stale == 0) return report;
		if (const std::string blocker = prefab_rebuild_blocker(*prefab); !blocker.empty()) {
			report.notes.push_back(std::format("The open prefab keeps the old range of {} node(s): {}", stale, blocker));
			return report;
		}
		const bool edited = prefab->edit([&](scn::prefab_desc& copy) { return mesh::retarget_shape_nodes(copy.get_root(), geometry, *range) > 0; }, "Rebuild shape nodes");
		if (!edited) report.notes.push_back(std::format("The open prefab could not be updated: its {} node(s) keep the old range", stale));
		return report;
	}

	std::string add_shape_to_prefab(action_registry& actions, prefab_document& prefab, const mesh::shape_request& request)
	{
		// shape.create writes three files; once it has, a refused node would leave them behind, so the document and the parent are checked first.
		const scn::prefab_desc* working = prefab.working();
		if (!working || prefab.edits_locked()) return "the prefab cannot be edited now";
		if (!node_at(working->get_root(), request.parent)) return "the node the shape goes under is gone";

		std::optional<scn::prefab_desc::prefab_node> node;
		if (!request.base_shape.empty()) {
			const mesh::base_shape* shape = mesh::find_base_shape(request.base_shape);
			if (!shape) return std::format("no base shape '{}'", request.base_shape);
			node = mesh::base_shape_node(*shape);
		} else {
			const json::object* args = request.create_args.if_object();
			if (!args) return "the request names no shape";
			if (std::string error = created_shape_node(actions, *args, node); !error.empty()) return error;
		}

		bool found_parent = false;
		const bool changed = prefab.edit([&](scn::prefab_desc& copy) {
			scn::prefab_desc::prefab_node* parent = node_at(copy.get_root(), request.parent);
			if (!parent) return false;
			found_parent = true;
			parent->children.push_back(std::move(*node));
			return true;
		}, "Add shape");
		if (changed) return {};
		return found_parent ? "the prefab cannot be edited now" : "the node the shape goes under is gone";
	}
}
