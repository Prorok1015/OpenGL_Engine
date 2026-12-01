#pragma once
#include "edt_data_document.h"
#include "edt_desc_file_commands.h"
#include "edt_instance_material.h"
#include <functional>
#include <optional>
#include <snk/model_codec/res_tag.h>
#include <string>
#include <string_view>

// "Save to asset" and "Save as new" of the material an instance gives a node (EPIC-82 8.2, 8.3, #1403): the window's value goes into a
// material file, and the node's record of it into a reference to that file. No ImGui; the buttons and the questions are the panel's.

namespace edt
{
	class document;
	class document_creator;
	class scene_document;
	struct editor_services;

	struct instance_material_save_ports
	{
		// Where the records of the instance nodes live: the level or a prefab document (level_owner / prefab_owner).
		instance_material_owner owner;
		editor_services& services;
		desc_file_layout files;
		// The document that has `tag` as its file (a window of the asset), or null. A window with unsaved edits stops "Save to asset".
		std::function<const document*(const res::tag&)> open_asset = {};
		// Tests: a non-empty answer is why the step named (`after_asset_file`) fails; the writes before it stay. Null in production.
		std::function<std::string(std::string_view step)> fail_step = {};
	};

	// How far a save got, for the caller that must say what is done when one fails halfway (`editor.save_to_asset`, `editor.save_as_new`).
	struct save_progress
	{
		// The material file holds the window's values (written, or already equal) / the new file was made.
		bool file_written = false;
		// The node's record is the file now (or there is no node: an orphan only makes the file).
		bool node_changed = false;
	};

	// The material file under the window's value (its `__parent`); nullopt when the value has none the editor can name.
	std::optional<res::tag> instance_asset_of(const data_document& window);

	// Why "Save to asset" cannot run now, in the order a person meets them; nullopt when it can. Play, a `__parent` the window cannot read, a
	// record that is not the one the window read (reload it first), the file of a lower layer or one that cannot be read, a project that may not
	// be written, an open window of the file with unsaved edits.
	std::optional<std::string> save_to_asset_blocker(const instance_material_save_ports& ports, const data_document& window);

	// EPIC-82 8.2, in this order (a failure stops there and says why):
	//  1. the checks of save_to_asset_blocker;
	//  2. the material file first: the window's value is written into it as a save of that file would (the references, the versions, the
	//     canonical form of a data document), nothing when the file already holds it;
	//  3. then the node: its record becomes the file (or goes, when the prefab gives that file), one step of the level's history; the level is dirty;
	//  4. the window reads the record again (done by the caller).
	// Only the window's own (not `__`) values are written into the file, over the file as it is now, so a change made to the file meanwhile stays.
	// A failure between 2 and 3 leaves the file with the new values and the node with its old record (which then differs from the file when the
	// window had edits): the person repeats the save, which finds the file equal and takes the record out. Undo of the step takes the node back;
	// the file stays written.
	std::optional<std::string> save_to_asset(const instance_material_save_ports& ports, const data_document& window, const instance_material_site& site,
		save_progress* progress = nullptr);

	// Why "Save as new" cannot run now: Play, the project may not be written, the value does not validate; for a link whose node is there
	// (`site` not null) also a record that is not the one the window read. A lower-layer base is no obstacle: the new file is a new one.
	std::optional<std::string> save_as_new_blocker(const instance_material_save_ports& ports, const document_creator& names, const data_document& window,
		const instance_material_site* site);

	// EPIC-82 8.3: `<folder>/<name>.mat.desc` = `{__type, __version, __parent: the old base, the window's own fields}`, never over a file (the name is
	// checked as Create Document checks it); then the node's record becomes that file. `site` null: the link is an orphan (its node is gone), only
	// the file is made. `created` is the new file on success. The name is the panel's to ask for.
	std::optional<std::string> save_as_new(const instance_material_save_ports& ports, const document_creator& names, const data_document& window,
		const instance_material_site* site, std::string_view folder, std::string_view name, res::tag& created, save_progress* progress = nullptr);
}
