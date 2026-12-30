#pragma once
#include <snk/editor/edt_registration.h>
#include <functional>
#include <optional>
#include <string>

namespace edt
{
	class action_registry;
	struct editor_events;
	class job_service;
	class play_input;

	struct play_input_commands_deps
	{
		play_input& input;
		job_service& jobs;
		// Told of an agent's input; null: nobody.
		editor_events* events = nullptr;
		// Why this caller may not send input to the game (no permission of the person, a project nobody trusts); nullopt: it may.
		std::function<std::optional<std::string>()> refusal;
		// Runs play_input::tick every frame while it returns true.
		std::function<void()> follow;
	};

	// play.input (#2252): steps of the pointer and the keys played into Play; the answer is a job that ends when they are.
	[[nodiscard]] registration register_play_input_command(action_registry& actions, play_input_commands_deps deps);
}
