#pragma once
#include <snk/command/cmd_registry.h>
#include <snk/command/cmd_types.h>
#include <snk/editor/edt_document_manager.h>
#include <snk/editor/edt_registration.h>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace edt
{
	// The agent's way into nested editing (EPIC-82 14, #1405): `editor.open` and `editor.chain`. `editor.save` comes with
	// the saves of the instance link (#1403).
	struct nested_edit_ports
	{
		document_manager& documents;
		// Opens `source` as the asset browser's double click does, quietly (no window comes to the front). False when nothing opens it.
		std::function<bool(const res::tag& source)> open_asset;
		// Opens `source` as an `instance` link of `parent` at `anchor`: the id of the link, or why not. Unset while no
		// document kind can be opened that way.
		std::function<std::optional<document_id>(document_id parent, const std::string& anchor, const res::tag& source, std::string& why)> open_instance;
	};

	void register_nested_edit_commands(cmd::command_registry& commands, nested_edit_ports ports, std::vector<registration>& out);
}
