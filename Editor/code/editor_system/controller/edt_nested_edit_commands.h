#pragma once
#include <snk/command/cmd_log_commands.h>
#include <snk/command/cmd_registry.h>
#include <snk/command/cmd_types.h>
#include <snk/editor/edt_document_manager.h>
#include <snk/editor/edt_registration.h>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace edt
{
	// The agent's way into nested editing (EPIC-82 14, #1405): `editor.open` and `editor.chain`. `editor.save` comes with
	// the saves of the instance link (#1403).
	// What `editor.open` of a file does: the decision, before anything opens.
	enum class open_status { open_it, not_found, not_openable, locked };

	struct open_decision
	{
		open_status status = open_status::open_it;
		std::string why;
	};

	// Only a data document opens without moving the person's windows (it does not become the active document); a prefab, mesh,
	// shader source, texture or picture and a module's kind open in a window of their own that comes to the front, so they are
	// the person's call. `kind_id` is the asset kind that would open `source` (empty: none).
	open_decision decide_agent_open(const res::tag& source, std::string_view kind_id, bool exists, const std::string& lock_reason);

	// The way out of `open_asset`: opened (the document is open), or why not.
	struct open_outcome
	{
		enum class code { opened, not_found, not_openable, locked, failed };
		code result = code::failed;
		std::string why;
	};

	struct nested_edit_ports
	{
		document_manager& documents;
		// Opens `source` as a data document, quietly. Unset: nothing opens.
		std::function<open_outcome(const res::tag& source)> open_asset{};
		// Why documents may not be opened now (Play); empty: they may. Read before a new document is opened.
		std::function<std::string()> lock_reason{};
		// What the texts of an answer pass for an agent (absolute paths hidden, #935); null: as they are.
		const cmd::log_read_filter* log_filter = nullptr;
		// Opens `source` as an `instance` link of `parent` at `anchor`: the id of the link, or why not. Unset while no
		// document kind can be opened that way.
		std::function<std::optional<document_id>(document_id parent, const std::string& anchor, const res::tag& source, std::string& why)> open_instance{};
	};

	void register_nested_edit_commands(cmd::command_registry& commands, nested_edit_ports ports, std::vector<registration>& out);
}
