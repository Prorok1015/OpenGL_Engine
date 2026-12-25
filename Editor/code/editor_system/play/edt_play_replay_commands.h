#pragma once
#include <snk/editor/edt_registration.h>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace edt
{
	class action_registry;
	class dialog_service;
	class play_replay;

	struct play_replay_commands_deps
	{
		std::function<play_replay*()> replay{};
		std::filesystem::path project_root{};
		// The file of Replay Input...; null: the menu has no such item.
		dialog_service* dialogs = nullptr;
	};

	// The recording inside the project that `given` names: relative to `root` or absolute, no link out of it. Empty, with
	// `error` set, when it is none.
	std::filesystem::path recording_in_project(const std::filesystem::path& root, std::string_view given, std::string& error);

	// play.record{on?} (menu Play > Record Input), play.replay{path} (a person confirms an agent's call; the file is inside the
	// project), play.replay_status, and the menu item Replay Input..., which takes a file from anywhere.
	[[nodiscard]] std::vector<registration> register_play_replay_commands(action_registry& actions, play_replay_commands_deps deps);
}
