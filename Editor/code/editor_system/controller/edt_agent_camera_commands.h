#pragma once
#include "edt_agent_camera.h"
#include <snk/command/cmd_log_commands.h>
#include <snk/command/cmd_registry.h>
#include <snk/editor/edt_registration.h>

#include <entt/entity/fwd.hpp>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace edt
{
	class document_manager;

	struct agent_camera_ports
	{
		agent_camera& camera;
		document_manager& documents;
		// viewport.capture is called through it, as the agent would.
		cmd::command_registry& commands;
		// The registry of a world by name; null: it is not loaded.
		std::function<entt::registry*(const std::string& world)> registry_of;
		// Selects the node of the active world (the hierarchy panel's way); false: that world is not the shown one, or the node is not there.
		std::function<bool(const std::string& world, const std::vector<std::uint64_t>& path, const std::vector<std::uint64_t>& target)> select;
		// Null: the text is shown as it is.
		const cmd::log_read_filter* log_filter = nullptr;
		// Not empty: selecting is off (Play runs, or a question of the editor waits): camera.select is disabled with this reason.
		std::function<std::string()> select_lock;
		// Seconds on the clock the camera uses; unset: agent_camera::now_seconds.
		std::function<double()> now;
		// How long camera.capture answers busy for a pose that was never drawn (a hidden window draws nothing) before it says so.
		double capture_patience_seconds = 10.0;
		// State of camera.capture: since when the pose it waits for has been waiting (negative: not waiting), and which pose.
		double capture_wait_since = -1.0;
		std::uint64_t capture_wait_pose = 0;
	};

	// The commands of the agent's camera (#1513): camera.state, camera.aim, camera.orbit, camera.capture (all `read`: they move only the agent's camera
	// and never the person's) and camera.select (a person confirms each call: it changes what the person has selected).
	void register_agent_camera_commands(cmd::command_registry& commands, agent_camera_ports ports, std::vector<registration>& out);
}
