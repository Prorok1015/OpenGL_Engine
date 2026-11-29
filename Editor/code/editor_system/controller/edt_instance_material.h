#pragma once
#include "edt_data_document.h"
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The material an instance gives a node of its prefab (EPIC-82 c, #1403): one `set /material` record of the instance node, shown as a
// data document in the embedded value mode (edt_data_document.h). No ImGui; the window and the Inspector's entry come from the host.

namespace edt
{
	class editor_services;
	class scene_document;

	// Where the record lives: the instance node (ids from the world's root), the mesh node below it (ids inside the prefab) and the key of
	// its mesh_node_desc component.
	struct instance_material_site
	{
		std::vector<std::uint64_t> instance;
		std::vector<std::uint64_t> target;
		std::string component;
	};

	// `node:<instance ids>[/<target ids>]/<component>/material`, ids in hex joined by `.`: one link per record of one parent.
	std::string instance_material_anchor(const instance_material_site& site);

	struct instance_material_value
	{
		data_document::embedded_value value;
		std::string error;
	};

	// What the window opens: the record's value, or a new one over the prefab's own material (`__parent` = its tag). The sink writes the
	// canonical value into the node's records of the active world of `scene` as one history step (`scene.commit`), and refuses when Play runs,
	// when the node or the world is gone, or when the record is not what it was at open or at the last save (changed in another window, undone).
	// `scene` must outlive the document made from it.
	instance_material_value instance_material_of(scene_document& scene, editor_services& services, const instance_material_site& site);
}
