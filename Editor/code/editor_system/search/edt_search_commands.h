#pragma once
#include "edt_search_go_to.h"
#include "edt_search_offers.h"
#include <snk/command/cmd_registry.h>
#include <snk/command/cmd_log_commands.h>
#include <snk/editor/edt_registration.h>
#include <snk/editor/edt_search_index.h>

#include <functional>
#include <string>
#include <vector>

namespace edt
{
	struct search_command_ports
	{
		search_index& index;
		// Null: the text is shown as it is.
		const cmd::log_read_filter* log_filter = nullptr;
		// Not empty: Play or another lock is on, and search.reveal answers busy with this reason.
		std::function<std::string()> lock_reason{};
		go_to_ports go_to{};
		// Where the results of an agent's search.query are offered to the person; null: not offered.
		search_offers* offers = nullptr;
	};

	// search.query (read) and search.reveal (asks the person each time) of the agent (#1512). search.reveal only shows a result with its reveal; it
	// never runs a command. Paths and titles go through agent_shown_text for an agent.
	void register_search_commands(cmd::command_registry& commands, search_command_ports ports, std::vector<registration>& out);
}
