#include "edt_play_input_commands.h"
#include "edt_play_input.h"
#include <snk/command/cmd_types.h>
#include <snk/editor/edt_action_registry.h>
#include <snk/editor/edt_job_service.h>
#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>
#include <chrono>
#include <cstdint>
#include <thread>
#include <utility>

namespace json = boost::json;

edt::registration edt::register_play_input_command(action_registry& actions, play_input_commands_deps deps)
{
	cmd::command_desc command;
	command.id = "play.input";
	command.summary = "Play the game as a person would: steps of the pointer and the keys, in pixels of a frame of viewport.capture of the "
		"view \"game\" (give its width and height). Play must be running. Needs the person's permission: their agent policy or "
		"--agent-play-input. Returns a job that ends when the steps are played: capture the game again to see what they did";
	command.category = cmd::agent_category::play;
	command.mutates = true;
	command.args_schema = json::parse(R"json({
		"type": "object",
		"properties": {
			"width": { "type": "integer", "minimum": 1, "maximum": 8192 },
			"height": { "type": "integer", "minimum": 1, "maximum": 8192 },
			"steps": {
				"type": "array", "minItems": 1, "maxItems": 64,
				"items": {
					"type": "object",
					"properties": {
						"type": { "type": "string", "enum": ["move", "down", "up", "click", "drag", "key", "wait"] },
						"x": { "type": "number" }, "y": { "type": "number" },
						"to_x": { "type": "number" }, "to_y": { "type": "number" },
						"button": { "type": "string", "description": "of the mouse; LEFT when left out" },
						"key": { "type": "string", "description": "a key by its name, as in the input actions: W, SPACE, ENTER" },
						"ms": { "type": "integer", "minimum": 0, "maximum": 10000, "description": "of a wait" }
					},
					"required": ["type"],
					"additionalProperties": false
				}
			}
		},
		"required": ["width", "height", "steps"],
		"additionalProperties": false
	})json");
	command.result_schema = json::parse(R"({"type":"object","properties":{"job":{"type":"integer"}},"required":["job"],"additionalProperties":false})");
	command.invoke = [&input = deps.input, &jobs = deps.jobs, refusal = std::move(deps.refusal), follow = std::move(deps.follow),
			lifetime = std::make_shared<ds::lifetime>()](const cmd::call& call) {
		if (call.from.kind != cmd::origin_kind::ui && call.from.kind != cmd::origin_kind::test) {
			if (const std::optional<std::string> why = refusal()) return cmd::result::failure(cmd::codes::denied, *why);
		}
		if (input.running()) return cmd::result::failure(cmd::codes::busy, "another play.input is running");
		const json::object& args = call.args.as_object();
		const glm::vec2 size{ args.at("width").to_number<float>(), args.at("height").to_number<float>() };
		std::vector<play_input_frame> frames;
		if (const std::string why = parse_play_input(args.at("steps").as_array(), size, frames); !why.empty()) {
			return cmd::result::failure(cmd::codes::invalid_args, why);
		}
		std::shared_ptr<play_input::outcome> outcome = input.start(std::move(frames), size, call.from.session);
		follow();
		const job_service::job_id job = jobs.start_with_result(ds::lane::compute, ds::task_desc{ "Agent plays the game", "agent", true },
			*lifetime, [outcome](ds::task_context& context) -> json::value {
				while (!outcome->finished.load(std::memory_order_acquire)) {
					if (context.stop.stop_requested()) outcome->cancelled.store(true, std::memory_order_release);
					context.throw_if_stopped();
					std::this_thread::sleep_for(std::chrono::milliseconds(10));
				}
				return json::object{ { "completed", outcome->stopped_by.empty() }, { "stopped_by", outcome->stopped_by },
					{ "frames_played", outcome->frames_played } };
			});
		return cmd::result::success(json::object{ { "job", job } });
	};
	return actions.add(std::move(command), std::nullopt);
}
