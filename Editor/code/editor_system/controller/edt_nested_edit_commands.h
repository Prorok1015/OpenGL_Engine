#pragma once
#include <snk/command/cmd_log_commands.h>
#include <snk/command/cmd_registry.h>
#include <snk/command/cmd_types.h>
#include <snk/editor/edt_document_manager.h>
#include <snk/editor/edt_registration.h>
#include <functional>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace edt
{
	// The agent's way into nested editing (EPIC-82 14, #1405): `editor.open`, `editor.chain`, `editor.save` of an instance link and its saves
	// into the material file and as a new one (`editor.save_to_asset`, `editor.save_as_new`).
	// What `editor.open` of a file does: the decision, before anything opens.
	enum class open_status { open_it, not_found, not_openable, locked };

	// Which quiet way a file opens by (#1499): none makes it the active document or brings a window to the front.
	enum class agent_open_route { data, prefab, mesh, shader_source };

	struct open_decision
	{
		open_status status = open_status::open_it;
		agent_open_route route = agent_open_route::data;
		std::string why;
	};

	// A data document (a .desc, a texture desc of the project's own layer), a prefab, a mesh and a shader source open
	// quietly; a picture or a texture of a lower layer has only a viewer (no document), a module's kind no quiet way.
	// `kind_id` is the asset kind that would open `source` (empty: none); `lower_layer` is read for a texture
	// desc only.
	open_decision decide_agent_open(const res::tag& source, std::string_view kind_id, bool exists,
		const std::string& lock_reason, bool lower_layer = false);

	// The way out of `open_asset`: opened, loading (a prefab: ask `editor.open` again), or why not.
	struct open_outcome
	{
		enum class code { opened, loading, not_found, not_openable, locked, failed };
		code result = code::failed;
		std::string why;
		// The document opened, when it is not the one find_by_source gives for the source (a mesh opened by its
		// geometry file is the document of its poly file); 0: look it up by the source.
		document_id document = 0;
	};

	// Why a save of an instance link is refused now: a `cmd::codes` code (or "disabled") and the reason said to the agent.
	struct save_refusal
	{
		std::string code;
		std::string why;
	};

	// What a save into a file did, also when it failed halfway: `why` is empty when it all went through.
	struct save_outcome
	{
		std::string why{};
		// The material file holds the values (written, or already equal) / the new file was made, whatever failed after.
		bool file_written = false;
		// The node's record is the file now: the save did what was asked, even if the window could not read the record again.
		bool node_changed = false;
	};

	struct nested_edit_ports
	{
		document_manager& documents;
		// Opens `source` quietly (decide_agent_open). Unset: nothing opens.
		std::function<open_outcome(const res::tag& source)> open_asset{};
		// Why documents may not be opened now (Play); empty: they may. Read before a new document is opened.
		std::function<std::string()> lock_reason{};
		// What the texts of an answer pass for an agent (absolute paths hidden, #935); null: as they are.
		const cmd::log_read_filter* log_filter = nullptr;
		// Opens `source` as an `instance` link of `parent` at `anchor`: the id of the link, or why not. Unset while no
		// document kind can be opened that way.
		std::function<std::optional<document_id>(document_id parent, const std::string& anchor, const res::tag& source, std::string& why)> open_instance{};
		// What keeps the instance link `link` from saving into its parent now (the parent cannot take it, the record is not the one the link
		// read): read by `editor.save` before the link's own save. Unset: nothing does.
		std::function<std::optional<save_refusal>(document_id link)> instance_save_refusal{};
		// "Save to asset" and "Save as new" of an instance link's material (EPIC-82 8.2, 8.3, `editor.save_to_asset`, `editor.save_as_new`). The
		// blockers say why the save cannot run now (nullopt: it can); the saves say what they did. Unset: the commands
		// answer `not_openable`.
		std::function<std::optional<std::string>(document_id link)> save_to_asset_blocker{};
		std::function<std::optional<std::string>(document_id link)> save_as_new_blocker{};
		std::function<save_outcome(document_id link)> save_to_asset{};
		std::function<save_outcome(document_id link, const std::string& folder, const std::string& name, res::tag& created)> save_as_new{};
		// Why `name` cannot be the name of a new material file in `folder` (as Create Document checks it); empty when it can. Read before the
		// save: such a refusal is `invalid_args`, a wrong argument, not a failed write. Unset: the save itself checks.
		std::function<std::string(const std::string& folder, const std::string& name)> new_name_problem{};
		// The file `save_as_new` makes for a folder and a name, under res:// (`materials/face.mat.desc`): the name with its suffix as Create Document
		// gives it. Null: folder/name as given.
		std::function<std::string(const std::string& folder, const std::string& name)> new_file_of{};
		// The names of the link's own fields that `save_to_asset` writes into the file (not the `__` ones).
		std::function<std::vector<std::string>(document_id link)> instance_fields{};
		// The material file under the link's value; nullopt when it has none the editor can name.
		std::function<std::optional<res::tag>(document_id link)> instance_asset{};
		// How many files use `asset` (asset.usages); nullopt while it is not counted: what a person is asked reads "users: unknown".
		std::function<std::optional<std::size_t>(const res::tag& asset)> asset_users{};
	};

	void register_nested_edit_commands(cmd::command_registry& commands, nested_edit_ports ports, std::vector<registration>& out);
}
