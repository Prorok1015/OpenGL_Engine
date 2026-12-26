#pragma once
#include <snk/command/cmd_log_commands.h>
#include <snk/command/cmd_registry.h>
#include <snk/editor/edt_registration.h>
#include <functional>

namespace aud { class audio_system; }

namespace edt
{
	struct audio_commands_deps
	{
		// Null when called: this editor has no sound.
		std::function<aud::audio_system*()> audio;
		// What log.read asks (#935): the name of the device passes it. May be null; else outlives the command.
		const cmd::log_read_filter* log_filter = nullptr;
	};

	// `audio.status`, read-only: what plays, through which device, and why nothing may be heard (#1976).
	[[nodiscard]] registration register_audio_status_command(cmd::command_registry& commands, audio_commands_deps deps);
}
