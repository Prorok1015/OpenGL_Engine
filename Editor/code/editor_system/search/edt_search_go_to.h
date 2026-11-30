#pragma once
#include <snk/editor/edt_search_index.h>

#include <functional>
#include <string>

namespace edt
{
	struct go_to_ports
	{
		// Runs a command result as a menu click does. Null: commands are not run (an agent's reveal only shows).
		std::function<bool(const std::string&)> run_command;
		// Puts a window forward by its title, once the go-to opened it.
		std::function<void(const std::string&)> focus_window;
	};

	// A result that has something to go to: a command, or a reveal. Notices and fields without a reveal do not.
	bool has_go_to(const search_hit& hit);

	// The one way to go to a result, for the search popup and search.reveal alike: runs its command, else calls its reveal, and puts the
	// window forward for a window or a setting. False: nothing to do, or it failed.
	bool go_to_result(const search_hit& hit, const go_to_ports& ports);
}
