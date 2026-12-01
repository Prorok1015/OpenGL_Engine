#pragma once
#include "edt_instance_material.h"
#include <snk/editor/edt_document.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace edt::override_edit { class view_cache; }

namespace edt
{
	class inspector_panel;
	class prefab_document;
	class scene_document;

	// Whose selection the Inspector shows: the level's (the default) or one node of one prefab document's working copy.
	// One field instead of swapped callbacks: the level and the prefab window never both own the Inspector.
	class inspector_target
	{
	public:
		bool is_prefab() const { return m_prefab != document_id{}; }
		document_id prefab() const { return m_prefab; }
		const std::vector<std::uint64_t>& path() const { return m_path; }
		// Non-empty: the Inspector shows a node of the prefab the node at path() instantiates (ids below it); its edits are records on that node.
		const std::vector<std::uint64_t>& target() const { return m_target; }
		// How often the document replaced its working copy when the node pointer was taken: a pointer taken before is stale.
		std::uint64_t replaced() const { return m_replaced; }

		void select_prefab(document_id prefab, std::vector<std::uint64_t> path, std::uint64_t replaced, std::vector<std::uint64_t> target = {})
		{
			m_prefab = prefab;
			m_path = std::move(path);
			m_target = std::move(target);
			m_replaced = replaced;
		}
		void set_replaced(std::uint64_t replaced) { m_replaced = replaced; }
		// The level owns the Inspector again.
		void reset()
		{
			m_prefab = document_id{};
			m_path.clear();
			m_target.clear();
			m_replaced = 0;
		}

	private:
		document_id m_prefab{};
		std::vector<std::uint64_t> m_path;
		std::vector<std::uint64_t> m_target;
		std::uint64_t m_replaced = 0;
	};

	// The Inspector's side of the prefab editor's hand-over: which node of which prefab it shows and with whose composed bases (the
	// prefab's, lent while it shows a prefab node; the level's given back on release). Needs no editor_context.
	class prefab_inspector_handover
	{
	public:
		explicit prefab_inspector_handover(inspector_panel& inspector) : m_inspector(inspector) {}

		const inspector_target& shown() const { return m_shown; }
		// The node `path` of `prefab` (`target` empty), or the node `target` below the instance at `path` (`listed`: a copy of it, shown
		// read-only; its edits become records on the instance node of the working copy). False when that instance node is not there.
		bool select(prefab_document& prefab, std::vector<std::uint64_t> path, std::vector<std::uint64_t> target, const scn::prefab_desc::prefab_node* listed,
			std::shared_ptr<override_edit::view_cache> prefab_view);
		// The Inspector's node pointers taken again from the working copy; false when its node is gone.
		bool retarget(prefab_document& prefab);
		// After a change of `prefab`: a replaced working copy (undo, Revert, a reload) is retargeted; false when the node is gone.
		bool follow(prefab_document& prefab);
		// An edit still waiting for its widget goes to the prefab first; `blank`: the Inspector shows nothing (else the level set its node).
		void release(bool blank);

	private:
		inspector_panel& m_inspector;
		inspector_target m_shown;
		scn::prefab_desc::prefab_node m_listed;
		std::shared_ptr<override_edit::view_cache> m_lent;
		std::shared_ptr<override_edit::view_cache> m_level_view;
	};

	// Where an Inspector edit goes: to the prefab document the selection belongs to (never to the level), else the level's
	// commit. False: the edit had nowhere to go (the prefab is gone).
	bool route_node_changed(const inspector_target& target, prefab_document* open_prefab, scene_document& level);

	// What "Edit..." of a material opens while the Inspector shows a node of a nested instance in a prefab: the record lives on the
	// instance node (the target's path, from the working copy's root), `target` the ids below it. Nullopt with `why` otherwise.
	struct prefab_material_request
	{
		document_id prefab{};
		instance_material_site site;
	};
	std::optional<prefab_material_request> prefab_material_request_of(const inspector_target& shown, std::vector<std::uint64_t> target,
		std::string component, std::string& why);
}
