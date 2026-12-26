#pragma once
#include "edt_desc_file_commands.h"
#include <snk/command/cmd_registry.h>
#include <snk/editor/edt_registration.h>
#include <functional>
#include <string>
#include <vector>

namespace cmd
{
	struct log_read_filter;
}

namespace edt
{
	class data_document;
	struct editor_services;

	// timeline.* (#1993, EPIC-83 US-83-E): a command reads or edits an open .anim.desc by the operations of the timeline
	// window (edt::timeline_edit). One command is one record of the document's history under the caller's origin; nothing
	// is saved here. A command that names a track, a key or an event by its number takes the `generation` the number was
	// read at. Main thread only.
	struct timeline_command_ports
	{
		editor_services& services;
		desc_file_layout layout;
		// The document of a clip, opened quietly when it is not open; null with the reason in `why`.
		std::function<data_document*(const res::tag& source, std::string& why)> open = nullptr;
		std::function<bool()> gesture_active = nullptr;
		// Whether the clip's window holds typed text it has not written yet.
		std::function<bool(const data_document&)> person_is_typing = nullptr;
		// Play: nothing is edited.
		std::function<bool()> locked = nullptr;
		// Runs an edit of the clip inside the caller's agent session (agent_sessions::edit_document).
		std::function<bool(data_document&, const cmd::origin&, const std::function<bool()>&)> session_edit = nullptr;
		const cmd::log_read_filter* log_filter = nullptr;
		editor_events* events = nullptr;
	};

	[[nodiscard]] std::vector<registration> register_timeline_commands(cmd::command_registry& commands, timeline_command_ports ports);
}
