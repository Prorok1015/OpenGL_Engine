#include "edt_play_commands.h"
#include "edt_play_session.h"
#include <snk/command/cmd_json_schema.h>
#include <snk/command/cmd_log_commands.h>
#include <snk/command/cmd_types.h>
#include <snk/common/logger/engine_log.h>
#include <snk/editor/edt_action_registry.h>
#include <snk/editor/edt_dialog_service.h>
#include <snk/editor/edt_editor_events.h>
#include <boost/json/array.hpp>
#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/string_view.hpp>
#include <cstdint>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace json = boost::json;

namespace {

	constexpr std::int64_t k_max_step_frames = 600;

	json::value status_schema()
	{
		return json::parse(R"json({
			"type": "object",
			"properties": {
				"state": { "type": "string", "enum": ["stopped", "playing", "paused"] },
				"frame": { "type": "integer", "minimum": 0, "description": "frames the play set simulated since Start (Play and Step frames; 0 when stopped); not app.advance's frame" },
				"worlds": { "type": "array", "items": { "type": "string" } },
				"pause": { "type": "object", "description": "Why Play stands, when the game or a break paused it", "properties": {
					"by": { "type": "string", "enum": ["game", "condition"] }, "reason": { "type": "string" },
					"frame": { "type": "integer", "minimum": 0 } }, "required": ["by", "reason", "frame"], "additionalProperties": false }
			},
			"required": ["state", "frame", "worlds"],
			"additionalProperties": false
		})json");
	}

	json::object status_of(const edt::play_session* play, const cmd::log_read_filter* filter, const cmd::origin& from)
	{
		json::array worlds;
		if (play) {
			for (const std::string& name : play->world_names()) worlds.emplace_back(json::string_view(name.data(), name.size()));
		}
		json::object status;
		status["state"] = json::string_view(edt::play_state_name(play ? play->state() : edt::play_state::stopped));
		status["frame"] = static_cast<std::int64_t>(play ? play->frames_run() : std::uint64_t{ 0 });
		status["worlds"] = std::move(worlds);
		if (const auto& pause = play ? play->paused_by() : std::nullopt) {
			// The game's own words; a break's reason is the person's list and counts.
			const bool redacted = pause->by == edt::play_reason::game && filter != nullptr && filter->redact;
			const std::string reason = redacted ? filter->redact(pause->reason, from) : pause->reason;
			status["pause"] = json::object{ { "by", edt::play_reason_name(pause->by) }, { "reason", reason },
				{ "frame", static_cast<std::int64_t>(pause->frame) } };
		}
		return status;
	}

	constexpr const char* k_breaks_schema = R"json({
		"type": "object",
		"properties": {
			"breaks": { "type": "array", "items": { "type": "object", "properties": {
				"component": { "type": "string" }, "count": { "type": "integer", "minimum": 0 }, "enabled": { "type": "boolean" },
				"known": { "type": "boolean", "description": "false: no component of that name, the break does nothing" }
			}, "required": ["component", "count", "enabled", "known"], "additionalProperties": false } },
			"problem": { "type": "string" }
		},
		"required": ["breaks"],
		"additionalProperties": false
	})json";

	constexpr const char* k_breaks_args_schema = R"json({
		"type": "object",
		"properties": {
			"breaks": { "type": "array", "maxItems": 64, "items": { "type": "object", "properties": {
				"component": { "type": "string", "maxLength": 200 }, "count": { "type": "integer", "minimum": 0 }, "enabled": { "type": "boolean" }
			}, "required": ["component", "count"], "additionalProperties": false } }
		},
		"required": ["breaks"],
		"additionalProperties": false
	})json";

	json::object breaks_of(edt::play_session& play)
	{
		json::array list;
		for (const edt::play_break& entry : play.breaks().list()) {
			list.push_back(json::object{ { "component", entry.component }, { "count", static_cast<std::int64_t>(entry.count) },
				{ "enabled", entry.enabled }, { "known", play.knows_component(entry.component) } });
		}
		json::object out{ { "breaks", std::move(list) } };
		if (!play.breaks().problem().empty()) out["problem"] = play.breaks().problem();
		return out;
	}

	edt::play_reason reason_of(const cmd::call& call)
	{
		return call.from.kind == cmd::origin_kind::agent ? edt::play_reason::agent : edt::play_reason::user;
	}

	constexpr std::size_t k_problems_in_dialog = 5;

	// The check refused Play: an agent (or a script) gets the list, a person is asked by the menu item (needs_input).
	cmd::result refused_by_check(const cmd::call& call, const std::vector<edt::preflight_problem>& found)
	{
		const bool person = call.from.kind == cmd::origin_kind::ui;
		return cmd::result{ false, person ? cmd::codes::needs_input : cmd::codes::failed, edt::problems_json(found),
			std::format("the check before Play found {} error(s); see `problems` (Problems, source 'play')", edt::error_count(found)) };
	}

	std::string question_text(const json::value& value)
	{
		std::size_t errors = 0;
		std::size_t warnings = 0;
		std::string listed;
		if (const json::object* object = value.if_object()) {
			if (const json::value* problems = object->if_contains("problems"); problems && problems->is_array()) {
				for (const json::value& row : problems->get_array()) {
					const json::object& item = row.get_object();
					if (item.at("severity").get_string() != "error") {
						++warnings;
						continue;
					}
					if (errors++ < k_problems_in_dialog) {
						const json::string& message = item.at("message").get_string();
						listed += std::format("\n- {}", std::string_view(message.data(), message.size()));
					}
				}
			}
		}
		std::string text = std::format("The check before Play found {} error(s) and {} warning(s):{}", errors, warnings, listed);
		if (errors > k_problems_in_dialog) text += std::format("\n... and {} more", errors - k_problems_in_dialog);
		text += "\n\nThe scene may not work as expected. Play anyway?";
		return text;
	}

	cmd::command_desc play_command(std::string id, std::string summary)
	{
		cmd::command_desc command;
		command.id = std::move(id);
		command.summary = std::move(summary);
		command.category = cmd::agent_category::play;
		command.mutates = true;
		command.result_schema = status_schema();
		return command;
	}

	edt::action_ui menu_item(std::string label)
	{
		edt::action_ui ui;
		ui.label = std::move(label);
		ui.menu_path = "Play";
		return ui;
	}

}

std::vector<edt::registration> edt::register_play_commands(action_registry& actions, play_commands_deps deps)
{
	const auto session = [play = std::move(deps.play)]() -> play_session* { return play ? play() : nullptr; };
	const auto unavailable = [] { return cmd::result::failure(cmd::codes::failed, "Play is not available"); };
	const auto reloading = [] { return cmd::result::failure(cmd::codes::busy, "module reload in progress"); };
	const auto replaying = [asked = std::move(deps.replaying)] { return asked && asked(); };
	const auto replay_runs = [] { return cmd::result::failure(cmd::codes::busy, "a replay of the input runs: play.stop ends it"); };
	std::vector<registration> out;
	out.reserve(9);
	const auto status_for = [filter = deps.log_filter](const play_session* play, const cmd::call& call) {
		return status_of(play, filter, call.from);
	};

	cmd::command_desc start = play_command("play.start",
		"Start Play of the scene as it is edited (saved or not); while paused, resume it. Returns the play status "
		"(frame: frames the play set simulated since Start, not app.advance's frame). An error of the check before Play refuses "
		"it: failed with {problems: [{severity, code, message, world, path?, json_path?}]}");
	start.enabled = [session] { return session() != nullptr; };
	start.invoke = [session, unavailable, reloading, status_for, replaying, replay_runs, editing = deps.person_is_editing](const cmd::call& call) {
		play_session* play = session();
		if (!play) return unavailable();
		if (play->reloading()) return reloading();
		// Resuming touches no document, as play.resume.
		if (play->state() == play_state::paused) {
			if (replaying()) return replay_runs();
			play->resume(reason_of(call));
			return cmd::result::success(status_for(play, call));
		}
		// Start locks the document: a value the person has not committed yet would be lost.
		if (call.from.kind == cmd::origin_kind::agent && editing && editing()) {
			return cmd::result::failure(cmd::codes::busy, "a person is in the middle of an edit; call again when it ends");
		}
		if (auto refused = play->start_refusal()) return cmd::result::failure(cmd::codes::failed, *refused);
		if (!play->start(reason_of(call))) {
			if (has_errors(play->last_check())) return refused_by_check(call, play->last_check());
			return cmd::result::failure(cmd::codes::failed, "Play did not start: see the log");
		}
		return cmd::result::success(status_for(play, call));
	};
	action_ui start_ui = menu_item("Play");
	start_ui.shortcut = "Ctrl+P";
	start_ui.dynamic_label = [session] {
		const play_session* play = session();
		return std::string{ play && play->state() == play_state::paused ? "Resume" : "Play" };
	};
	// Ctrl+P in a text field (a rename in the hierarchy) is typing.
	start_ui.yields_to_text_input = true;
	// Not greyed for a refusal (a level loading): with a dialog service the click says why instead.
	start_ui.enabled = [session, replaying, editing = deps.person_is_editing, says_why = deps.dialogs != nullptr] {
		const play_session* play = session();
		return play && !play->reloading() && !replaying() && (play->state() == play_state::paused
			|| (!play->active() && (says_why || !play->start_refusal()) && !(editing && editing())));
	};
	if (deps.dialogs) {
		// The question can be answered after the commands are gone (the dialog queue outlives them, and `session` and
		// `show_problems` reach their owner): a registration of its own holds this token.
		auto alive = std::make_shared<int>(0);
		const std::weak_ptr<int> token = alive;
		std::weak_ptr<void> held_by_registration = alive;
		out.push_back(registration(std::move(held_by_registration), [keep = std::move(alive)]() mutable { keep.reset(); }));
		start_ui.activate = [&actions, session, token, dialogs = deps.dialogs, show_problems = deps.show_problems] {
			const action_result outcome = actions.invoke("play.start", json::object{});
			if (outcome.ok) return;
			if (outcome.code != cmd::codes::needs_input) {
				dialogs->message(message_level::warning, std::format("Play did not start: {}", outcome.error));
				return;
			}
			dialogs->choose("Play with problems?", question_text(outcome.value), { "Play anyway", "Show problems", "Cancel" },
				[&actions, session, token, show_problems](std::optional<std::size_t> answer) {
					if (token.expired()) return;
					if (!answer) {
						// Headless: nobody answers, Play stays off.
						egLOG_WARN("play", "Play not started: the check before Play found errors and nobody allowed it, see Problems (source 'play')");
						return;
					}
					if (*answer == 1 && show_problems) show_problems();
					if (*answer != 0) return;
					play_session* play = session();
					if (!play) return;
					play->allow_problems_once();
					const action_result started = actions.invoke("play.start", json::object{});
					// A start refused for another reason must not leave the allowance for a later Play.
					play->drop_problems_allowance();
					if (!started.ok) egLOG_WARN("play", "Play did not start: {}", started.error);
				});
		};
	}
	out.push_back(actions.add(std::move(start), std::move(start_ui)));

	cmd::command_desc pause = play_command("play.pause", "Pause Play (the time stops, the worlds stay). Returns the play status");
	pause.enabled = [session] {
		const play_session* play = session();
		return play && play->state() == play_state::playing;
	};
	pause.invoke = [session, unavailable, reloading, status_for, replaying, replay_runs](const cmd::call& call) {
		play_session* play = session();
		if (!play) return unavailable();
		if (play->reloading()) return reloading();
		if (replaying()) return replay_runs();
		play->pause(reason_of(call));
		return cmd::result::success(status_for(play, call));
	};
	action_ui pause_ui = menu_item("Pause");
	// The command answers busy during a module reload; the menu item is greyed then.
	pause_ui.enabled = [session, replaying] {
		const play_session* play = session();
		return play && !play->reloading() && !replaying() && play->state() == play_state::playing;
	};
	out.push_back(actions.add(std::move(pause), std::move(pause_ui)));

	cmd::command_desc step = play_command("play.step",
		"While Play is paused, run n (1..600, default 1) frames of one fixed step each on the next frames, then pause again; "
		"while playing it fails: pause first. Returns the play status (frame counts the step's frames once they ran)");
	step.args_schema = json::parse(R"json({
		"type": "object",
		"properties": { "n": { "type": "integer", "minimum": 1, "maximum": 600, "description": "frames to run, default 1" } },
		"additionalProperties": false
	})json");
	step.enabled = [session] {
		const play_session* play = session();
		return play && play->active();
	};
	step.invoke = [session, unavailable, reloading, status_for, replaying, replay_runs](const cmd::call& call) {
		play_session* play = session();
		if (!play) return unavailable();
		if (play->reloading()) return reloading();
		if (replaying()) return replay_runs();
		if (play->state() == play_state::playing) return cmd::result::failure(cmd::codes::failed, "Play is running: pause first");
		std::int64_t frames = 1;
		if (const json::value* n = call.args.as_object().if_contains("n")) {
			const std::optional<std::int64_t> given = cmd::json_schema::integer_of(*n);
			if (!given || *given < 1 || *given > k_max_step_frames) {
				return cmd::result::failure(cmd::codes::invalid_args, "n is not an integer in 1..600");
			}
			frames = *given;
		}
		if (!play->step(static_cast<std::uint32_t>(frames), reason_of(call))) return unavailable();
		return cmd::result::success(status_for(play, call));
	};
	action_ui step_ui = menu_item("Step");
	step_ui.enabled = [session, replaying] {
		const play_session* play = session();
		return play && !play->reloading() && !replaying() && play->state() == play_state::paused;
	};
	out.push_back(actions.add(std::move(step), std::move(step_ui)));

	cmd::command_desc stop = play_command("play.stop",
		"Stop Play: the play worlds are destroyed and the editor is back as before Start. Returns the play status");
	stop.enabled = [session] {
		const play_session* play = session();
		return play && play->active();
	};
	stop.invoke = [session, unavailable, status_for](const cmd::call& call) {
		play_session* play = session();
		if (!play) return unavailable();
		play->stop(reason_of(call));
		return cmd::result::success(status_for(play, call));
	};
	action_ui stop_ui = menu_item("Stop");
	stop_ui.separator_before = true;
	out.push_back(actions.add(std::move(stop), std::move(stop_ui)));

	cmd::command_desc resume = play_command("play.resume", "Resume paused Play. Returns the play status");
	resume.enabled = [session] {
		const play_session* play = session();
		return play && !play->reloading() && play->state() == play_state::paused;
	};
	resume.invoke = [session, unavailable, reloading, status_for, replaying, replay_runs](const cmd::call& call) {
		play_session* play = session();
		if (!play) return unavailable();
		if (play->reloading()) return reloading();
		if (replaying()) return replay_runs();
		play->resume(reason_of(call));
		return cmd::result::success(status_for(play, call));
	};
	out.push_back(actions.add(std::move(resume), std::nullopt));

	cmd::command_desc status = play_command("play.status",
		"The play status: state (stopped, playing, paused), frame (frames the play set simulated since Start, Play and Step "
		"frames only; not app.advance's frame, which counts the editor's frames), worlds (of Play)");
	status.mutates = false;
	status.invoke = [session, status_for](const cmd::call& call) { return cmd::result::success(status_for(session(), call)); };
	out.push_back(actions.add(std::move(status), std::nullopt));

	cmd::command_desc breaks = play_command("play.breaks",
		"The Play breakpoints: pause when more than `count` entities have the component. The person's own, not data of the project");
	breaks.mutates = false;
	breaks.result_schema = json::parse(k_breaks_schema);
	breaks.invoke = [session, unavailable](const cmd::call&) {
		play_session* play = session();
		if (!play) return unavailable();
		return cmd::result::success(breaks_of(*play));
	};
	out.push_back(actions.add(std::move(breaks), std::nullopt));

	cmd::command_desc breaks_set = play_command("play.breaks_set", "Replace the Play breakpoints (component: its name in the catalog)");
	breaks_set.args_schema = json::parse(k_breaks_args_schema);
	breaks_set.result_schema = json::parse(k_breaks_schema);
	breaks_set.invoke = [session, unavailable](const cmd::call& call) {
		play_session* play = session();
		if (!play) return unavailable();
		// A broken or newer file is written over only by the person.
		if (!play->breaks().problem().empty() && call.from.kind != cmd::origin_kind::ui) {
			return cmd::result::failure(cmd::codes::failed, play->breaks().problem());
		}
		std::vector<play_break> list;
		for (const json::value& item : call.args.as_object().at("breaks").as_array()) {
			const json::object& entry = item.as_object();
			const auto count = cmd::json_schema::integer_of(entry.at("count"));
			if (!count || *count < 0) return cmd::result::failure(cmd::codes::invalid_args, "count is not an integer that fits");
			const json::value* enabled = entry.if_contains("enabled");
			list.push_back({ std::string(entry.at("component").as_string()), static_cast<std::uint64_t>(*count), !enabled || enabled->as_bool() });
		}
		if (const std::optional<std::string> error = play->breaks().set(std::move(list))) {
			return cmd::result::failure(cmd::codes::failed, *error);
		}
		return cmd::result::success(breaks_of(*play));
	};
	out.push_back(actions.add(std::move(breaks_set), std::nullopt));
	return out;
}

edt::play_frame_commands edt::register_play_frame_commands(app::frame_command_registrations& core,
	cmd::command_registry& commands, app::frame_control& control, std::function<bool()> play_active, editor_events& events)
{
	// First: the same ids again would be refused.
	core = app::frame_command_registrations{};
	play_frame_commands out;
	out.commands = app::register_frame_commands(commands, control,
		app::frame_command_options{ .category = cmd::agent_category::play, .enabled = std::move(play_active) });
	out.release_on_stop = events.play_state_changed.subscribe([&control](play_state state, play_reason) {
		if (state == play_state::stopped) control.release();
	});
	return out;
}
