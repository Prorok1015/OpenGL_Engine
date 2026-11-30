#pragma once
#include <snk/editor/edt_search_sources.h>
#include <functional>

namespace edt
{
	class scene_document;

	// The nodes of the world shown now, parents before children, as the scene source of the search index reads them: the path is the
	// node ids below the world root (what the hierarchy's select_path takes). A node of an instantiated prefab is not a node of the
	// desc, so it is not listed.
	void visit_scene_nodes(const scene_document& state, const std::function<void(const scene_search_node&)>& visit);
}
