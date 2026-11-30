#pragma once
#include "edt_data_document.h"
#include <snk/scene/level/scn_prefab_desc.h>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <snk/model_codec/res_tag.h>
#include <snk/resource/res_diagnostics.h>
#include <string>
#include <string_view>
#include <vector>

// The material an instance gives a node of its prefab (EPIC-82 c, #1403): one `set /material` record of the instance node, shown as a
// data document in the embedded value mode (edt_data_document.h). No ImGui; the window and the Inspector's entry come from the host.

namespace edt
{
	struct editor_services;
	class prefab_document;
	class document_manager;
	class scene_document;
	class document_manager;
	struct save_refusal;

	// Where the record lives: the world (by name: the window keeps writing into the world it was opened for when another one is active
	// later), the instance node (ids from the world's root), the mesh node below it (ids inside the prefab) and the key of its mesh_node_desc
	// component.
	struct instance_material_site
	{
		std::string world;
		std::vector<std::uint64_t> instance;
		std::vector<std::uint64_t> target;
		std::string component;
		// The prefab document the record lives in (its source tag), empty: the level's world `world`. The anchor of a level's record is the same
		// text whether or not this field exists, so the form of an anchor is a contract (agents and `editor.open` read it).
		std::string prefab{};
	};

	// The document that holds the records of an instance node: the level (a world of it) or a prefab document (its working copy). The save of a
	// value and the checks around it know nothing else of where the record lives. The level's functions hold a reference to the scene (it outlives
	// every window); a prefab's owner made by `prefab_owner(documents, id)` finds its document by id at every call, so a window whose prefab was
	// closed (a dirty one stays as an orphan) reads "no node, locked" instead of a freed working copy.
	struct instance_material_owner
	{
		// The instance node of `site`, or null when it is not there. Reads work while Play runs.
		std::function<const scn::prefab_desc::prefab_node*(const instance_material_site&)> node;
		std::function<bool()> locked;
		// Gives `change` the instance node of `site` and ends the edit as the document does for one step of its history (the level: commit; the prefab
		// document: edit). Empty when done, else why not (the node is gone, the document is closed or locked); `change` was not called then.
		std::function<std::string(const instance_material_site&, std::string_view label, const std::function<void(scn::prefab_desc::prefab_node&)>& change)> write;
		// The nodes whose records count for the limit of different embedded materials: every world of the level, or the one working copy.
		std::function<std::vector<const scn::prefab_desc::prefab_node*>()> roots;
		// For the texts: "the world 'w0'", "the prefab 'x.prefab.desc'".
		std::string name;
	};
	// What an agent is told for a link, or a parent, that is a prefab document: the three agent actions of nested editing work on the open level only (#1588).
	inline constexpr const char* k_agent_under_prefab_text = "agents do not edit the material of an instance inside a prefab yet (#1588): only a record of the open level can be opened and saved";
	instance_material_owner level_owner(scene_document& scene);
	// The prefab document `id` of `documents`, looked up at every call: closed meanwhile, its node is gone, it is locked and a write is refused.
	instance_material_owner prefab_owner(document_manager& documents, document_id id);
	// Over a document the caller keeps alive for as long as the owner is used (a test, a call that ends in the same frame). Never stored in a window.
	instance_material_owner prefab_owner(prefab_document& prefab);

	// `world:<name>/node:<instance ids>[/<target ids>]/<component>/material`, ids in hex joined by `.`, a `/` or `%` of a name written as `%2F`
	// or `%25`: one link per record of one parent. For a prefab document the first part is `prefab:<its source tag, escaped the same way>`
	// in place of `world:<name>`.
	std::string instance_material_anchor(const instance_material_site& site);
	// The tag a path given by an agent names: a path with a scheme (`res://a`) as it is, one without (`a`) below res://.
	res::tag tag_of_text(std::string_view text);
	// The site an anchor names: the inverse of instance_material_anchor; nullopt for any other text, a world with no name and an anchor that
	// is not written the way instance_material_anchor writes it (upper-case or zero-led ids): a link is found by the text of its anchor.
	std::optional<instance_material_site> parse_instance_material_anchor(std::string_view anchor);
	// Why `value` (the value of a record) is not an instance of the material file `expected`: its `__parent` is another file. nullopt when
	// it is `expected`, and for an embedded material with no `__parent` or an empty one (it is no file, any `expected` is taken). A `__parent`
	// that is no string is a mismatch too.
	std::optional<std::string> instance_parent_mismatch(const boost::json::object& value, const res::tag& expected);
	// What the window of the `instance` link `link` (opened for `site`) does when the level changed (#1404): the
	// instance node gone closes a clean window and makes one with edits an orphan (`anchor_gone`: its edits stay,
	// nothing is written); the node back (an undo) makes such an orphan the instance link again. Then a clean window
	// reads the record again and one with edits keeps them (its save is refused while the record is not what it read).
	// A `parent_closed` orphan and any other document are left alone.
	void follow_instance_material(document_manager& documents, scene_document& scene,
		const instance_material_site& site, document_id link);
	// The same for the records of any owner: `parent` is the document the link was opened under (the level or a prefab document); an orphan
	// whose node is back returns to it.
	void follow_instance_material(document_manager& documents, const instance_material_owner& owner, const instance_material_site& site,
		document_id link, document_id parent);

	struct instance_material_value
	{
		data_document::embedded_value value;
		std::string error;
	};

	// What the window opens: the record's value, or a new one over the prefab's own material (`__parent` = its tag). The sink writes the
	// canonical value into the node's records of the world `site` names as one history step (`scene.commit`: the live material is patched when
	// the world is the active one and the edit allows it, else the world is rebuilt), and refuses when Play runs, when the node or the world is
	// gone, or when the record is not what it was when the window read it (changed in another window, undone): the owner's `reread` reads it
	// again, which `data_document::reload()` and a clean link following the level do. `scene` and `services` must outlive the document.
	// The ids from the root of the active world down to the node `id` (the instance node of a site); empty when it is not in it.
	std::vector<std::uint64_t> instance_path_of(const scene_document& scene, std::uint64_t id);

	// `distinct_limit` (null or 0: none): how many different embedded materials the records of all the worlds of the level may hold; a save that
	// would make one more is refused with the number (every different value is a material the renderer builds and caches, EPIC-82 12). Asked at
	// every save, so a changed setting is taken. A save that replaces the only user of its old value does not count it twice.
	instance_material_value instance_material_of(scene_document& scene, editor_services& services, const instance_material_site& site,
		std::function<std::size_t()> distinct_limit = {});
	// The same over any owner of records (the level or a prefab document); the limit counts the owner's own records.
	instance_material_value instance_material_of(instance_material_owner owner, editor_services& services, const instance_material_site& site,
		std::function<std::size_t()> distinct_limit = {});

	// Why a save of `window` (the value of a record of the level) cannot write now, in the order a person meets them: Play, then a `__parent` the
	// window cannot read; nullopt when it can. Whether the record is still the one the window read is the sink's own refusal at save time. The
	// level file having changed on disk is not one: the save writes the level's working copy, the file is the level's own save to ask about.
	std::optional<std::string> instance_write_blocker(const scene_document& scene, const data_document& window);
	std::optional<std::string> instance_write_blocker(bool locked, const data_document& window);

	// Whether the instance node of `site` is still in its world (a link whose node is gone is an orphan: the record it edited has nowhere to go).
	bool instance_node_exists(const scene_document& scene, const instance_material_site& site);
	bool instance_node_exists(const instance_material_owner& owner, const instance_material_site& site);

	// The node side of "Save to asset" and "Save as new": the record of `site` becomes the file `file` (a string tag: `/material` of the node is that
	// material file), or no record at all when the prefab already gives that file. One step of the level's history, named `label`; the live
	// material is patched as for any record of `/material`. Empty when done, else why not (Play, the node or the game layer is gone); nothing is
	// changed then.
	std::string redirect_instance_material(scene_document& scene, editor_services& services, const instance_material_site& site, const res::tag& file,
		std::string_view label);
	std::string redirect_instance_material(const instance_material_owner& owner, editor_services& services, const instance_material_site& site,
		const res::tag& file, std::string_view label);
	// What keeps `editor.save` from saving the link `link` into `scene` (EPIC-82 14, #1405), in this order: it is no embedded record of that level
	// (`invalid_args`), its blocker above (`disabled`), the record is not the one it read (`stale`). nullopt when the save may run.
	std::optional<save_refusal> instance_save_refusal_of(const scene_document& scene, document_manager& documents, document_id link);

	// The Problems row (source `desc`) of an `instance` window: one error naming its `__parent` when the window cannot read it, none when it
	// can; `level` is the file the row leads to (the record lives in the level). Dropping the scope is the publisher's answer to no rows.
	std::vector<res::diagnostic> instance_chain_rows(const data_document& window, const res::tag& level);
}
