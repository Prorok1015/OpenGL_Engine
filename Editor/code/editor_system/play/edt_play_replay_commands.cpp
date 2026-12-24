#include "edt_play_replay_commands.h"
#include "edt_play_replay.h"
#include <snk/command/cmd_types.h>
#include <snk/common/fs_paths.h>
#include <snk/editor/edt_action_registry.h>
#include <snk/editor/edt_dialog_service.h>
#include <boost/json/array.hpp>
#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>
#include <cstdint>
#include <format>
#include <optional>
#include <system_error>
#include <utility>

namespace json = boost::json;
namespace fs = std::filesystem;

namespace
{
	std::string shown_path(const fs::path& root, const fs::path& file)
	{
		if (file.empty()) return {};
		return fs_paths::generic_utf8_of(fs_paths::is_inside(root, file) ? file.lexically_relative(root) : file);
	}

	json::value status_schema()
	{
		return json::parse(R"json({
			"type": "object",
			"properties": {
				"recording": {
					"type": "object",
					"properties": {
						"on": { "type": "boolean", "description": "every Play from its start is recorded" },
						"writing": { "type": "boolean" },
						"file": { "type": "string", "description": "the last recording, relative to the project; empty: none yet" },
						"frames": { "type": "integer", "minimum": 0 }
					},
					"required": ["on", "writing", "file", "frames"],
					"additionalProperties": false
				},
				"replay": {
					"type": "object",
					"properties": {
						"state": { "type": "string", "enum": ["none", "loading", "running", "matched", "diverged", "stuck", "stopped", "refused"] },
						"file": { "type": "string" },
						"frames": { "type": "integer", "minimum": 0 },
						"frames_total": { "type": "integer", "minimum": 0 },
						"checks": { "type": "integer", "minimum": 0, "description": "how many times the state was compared" },
						"message": { "type": "string" },
						"warnings": { "type": "array", "items": { "type": "string" } },
						"problems": { "type": "array", "items": { "type": "object" }, "description": "what the check before Play refused the replay for, as play.start gives it" }
					},
					"required": ["state", "file", "frames", "frames_total", "checks", "message", "warnings", "problems"],
					"additionalProperties": false
				}
			},
			"required": ["recording", "replay"],
			"additionalProperties": false
		})json");
	}

	json::object status_of(const edt::play_replay& replay, const fs::path& root)
	{
		const edt::play_replay::replay_state state = replay.state();
		json::array warnings;
		for (const std::string& warning : state.warnings) warnings.push_back(json::string_view(warning));
		return {
			{ "recording", {
				{ "on", replay.recording_on() },
				{ "writing", replay.recording() },
				{ "file", shown_path(root, replay.recorded_file()) },
				{ "frames", static_cast<std::int64_t>(replay.recorded_frames()) } } },
			{ "replay", {
				{ "state", edt::to_string(state.at) },
				{ "file", shown_path(root, state.file) },
				{ "frames", static_cast<std::int64_t>(state.frames) },
				{ "frames_total", static_cast<std::int64_t>(state.frames_total) },
				{ "checks", static_cast<std::int64_t>(state.checks) },
				{ "message", state.message },
				{ "warnings", std::move(warnings) },
				{ "problems", edt::problems_json(state.problems).at("problems") } } } };
	}

	cmd::command_desc replay_command(std::string id, std::string summary)
	{
		cmd::command_desc command;
		command.id = std::move(id);
		command.summary = std::move(summary);
		command.category = cmd::agent_category::play;
		command.mutates = true;
		command.result_schema = status_schema();
		return command;
	}

	std::string path_of(const cmd::call& call)
	{
		const json::object* args = call.args.if_object();
		const json::value* path = args ? args->if_contains("path") : nullptr;
		return path && path->is_string() ? std::string{ path->get_string() } : std::string{};
	}
}

fs::path edt::recording_in_project(const fs::path& root, std::string_view given, std::string& error)
{
	error.clear();
	std::error_code ec;
	const fs::path asked = fs_paths::path_from_utf8(given);
	const fs::path real_root = fs::canonical(root, ec);
	const fs::path named = asked.is_absolute() ? asked : root / asked;
	const fs::path file = ec ? fs::path{} : fs::canonical(named, ec);
	if (ec || !fs::is_regular_file(file, ec)) {
		error = std::format("there is no file '{}'", given);
	} else if (!fs_paths::is_inside(real_root, file)) {
		error = std::format("'{}' is outside the project", given);
	} else if (file.extension() != fs::path{ gs::k_recording_extension }) {
		error = std::format("'{}' is no recording ({})", given, gs::k_recording_extension);
	}
	return error.empty() ? named : fs::path{};
}

std::vector<edt::registration> edt::register_play_replay_commands(action_registry& actions, play_replay_commands_deps deps)
{
	const auto of = [replay = std::move(deps.replay)]() -> play_replay* { return replay ? replay() : nullptr; };
	const auto unavailable = [] { return cmd::result::failure(cmd::codes::failed, "Play is not available"); };
	std::vector<registration> out;
	out.reserve(4);

	cmd::command_desc record = replay_command("play.record",
		"Turn the recording of the input on or off (on without the argument). While it is on, every Play is written from its start to "
		"its Stop into .cache/replays/ of the project: the input of the game window, the time of each frame, the seed and digests of the "
		"state. Turning it off does not end a recording that is being written. Returns the status of recording and replay");
	record.args_schema = json::parse(R"json({
		"type": "object",
		"properties": { "on": { "type": "boolean" } },
		"additionalProperties": false
	})json");
	record.enabled = [of] { return of() != nullptr; };
	record.invoke = [of, unavailable, root = deps.project_root](const cmd::call& call) {
		play_replay* replay = of();
		if (!replay) return unavailable();
		const json::value* on = call.args.as_object().if_contains("on");
		replay->set_recording(!on || on->as_bool());
		return cmd::result::success(status_of(*replay, root));
	};
	action_ui record_ui;
	record_ui.label = "Record Input";
	record_ui.menu_path = "Play";
	record_ui.separator_before = true;
	record_ui.checked = [of] {
		const play_replay* replay = of();
		return replay && replay->recording_on();
	};
	record_ui.activate = [&actions, of] {
		const play_replay* replay = of();
		if (replay) actions.invoke("play.record", json::object{ { "on", !replay->recording_on() } });
	};
	out.push_back(actions.add(std::move(record), std::move(record_ui)));

	cmd::command_desc start = replay_command("play.replay",
		"Open the level of a recording of the input (a .replay file inside the project), start Play and drive it with the recording instead "
		"of the live input. The state is compared with the recording's; Play is paused where the replay ends or parts from it. Stop Play "
		"first. Errors of the check before Play refuse it as they refuse play.start. Returns at once: poll play.replay_status until its state is neither loading nor running");
	start.args_schema = json::parse(R"json({
		"type": "object",
		"properties": { "path": { "type": "string", "minLength": 1, "description": "relative to the project" } },
		"required": ["path"],
		"additionalProperties": false
	})json");
	start.risk = cmd::danger::confirm;
	start.describe = [](const cmd::call& call) -> std::optional<std::string> {
		return std::format("Opens the level of the recording '{}' and plays it with the recorded input.", path_of(call));
	};
	start.enabled = [of] { return of() != nullptr; };
	start.invoke = [of, unavailable, root = deps.project_root](const cmd::call& call) {
		play_replay* replay = of();
		if (!replay) return unavailable();
		std::string error;
		const fs::path file = recording_in_project(root, path_of(call), error);
		if (error.empty()) error = replay->start(file, call.from.kind != cmd::origin_kind::agent);
		if (!error.empty()) return cmd::result::failure(cmd::codes::failed, error);
		return cmd::result::success(status_of(*replay, root));
	};
	std::optional<action_ui> start_ui;
	if (deps.dialogs) {
		start_ui.emplace();
		start_ui->label = "Replay Input...";
		start_ui->menu_path = "Play";
		start_ui->enabled = [of] {
			const play_replay* replay = of();
			return replay && !replay->replaying();
		};
		start_ui->activate = [of, dialogs = deps.dialogs, root = deps.project_root] {
			std::error_code ec;
			const fs::path folder = root / ".cache" / gs::k_recordings_folder;
			dialogs->pick_file({ "Replay Input", fs::is_directory(folder, ec) ? folder : root, { std::string{ gs::k_recording_extension } } },
				[of, dialogs](const fs::path& file) {
					play_replay* replay = of();
					if (!replay) return;
					if (const std::string error = replay->start(file, true); !error.empty()) dialogs->message(message_level::warning, error);
				});
		};
	}
	out.push_back(actions.add(std::move(start), std::move(start_ui)));

	cmd::command_desc status = replay_command("play.replay_status",
		"Where the recording and the replay of the input stand. A replay that `diverged` names the frame, the world and the component in "
		"`message`; the state parted between that check and the one before it");
	status.mutates = false;
	status.invoke = [of, unavailable, root = deps.project_root](const cmd::call&) {
		const play_replay* replay = of();
		return replay ? cmd::result::success(status_of(*replay, root)) : unavailable();
	};
	out.push_back(actions.add(std::move(status), std::nullopt));
	return out;
}
