#include "edt_agent_camera_commands.h"
#include "edt_agent_capture_limits.h"
#include "edt_agent_job_result.h"
#include "edt_document_cast.h"
#include "edt_scene_document.h"
#include "../core/edt_scene_ref.h"
#include "../search/edt_search_text.h"

#include <snk/command/cmd_json_schema.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/scn_model.h>

#include <boost/json/array.hpp>
#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>

#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>
#include <format>
#include <memory>
#include <optional>

namespace json = boost::json;

namespace
{
	constexpr float k_max_pitch = glm::radians(89.f);
	constexpr double k_max_coordinate = 1.0e6;

	double now_of(const edt::agent_camera_ports& ports)
	{
		return ports.now ? ports.now() : edt::agent_camera::now_seconds();
	}

	// A JSON number that is finite; nullopt for anything else.
	std::optional<double> number_of(const json::value& value)
	{
		if (!value.is_number()) return std::nullopt;
		const double number = value.to_number<double>();
		if (!std::isfinite(number)) return std::nullopt;
		return number;
	}

	std::string shown(const edt::agent_camera_ports& ports, std::string_view text, const cmd::call& call)
	{
		return edt::agent_shown_text(ports.log_filter, text, call.from);
	}

	struct aim_target
	{
		glm::vec3 point{ 0.f };
		// What the indicator and the answer call it: a node's name, or "a point".
		std::string name;
	};

	// A node of the scene or a point: the same place for aim and for capture. `error` is filled when it is neither.
	std::optional<aim_target> target_of(const edt::agent_camera_ports& ports, const json::object& args, const cmd::call& call, cmd::result& error)
	{
		if (const json::value* point = args.if_contains("point")) {
			const json::array* items = point->if_array();
			if (!items || items->size() != 3) {
				error = cmd::result::failure(cmd::codes::invalid_args, "point is [x, y, z]");
				return std::nullopt;
			}
			aim_target out;
			for (std::size_t i = 0; i < 3; ++i) {
				const json::value& item = (*items)[i];
				const std::optional<double> value_opt = number_of(item);
				if (!value_opt) {
					error = cmd::result::failure(cmd::codes::invalid_args, "point is three numbers");
					return std::nullopt;
				}
				const double value = *value_opt;
				if (std::abs(value) > k_max_coordinate) {
					error = cmd::result::failure(cmd::codes::invalid_args, "a coordinate of point is out of range");
					return std::nullopt;
				}
				out.point[static_cast<int>(i)] = static_cast<float>(value);
			}
			out.name = "a point";
			return out;
		}
		const json::value* ref = args.if_contains("ref");
		if (!ref) {
			error = cmd::result::failure(cmd::codes::invalid_args, "give ref (a node, from scene.query) or point ([x, y, z])");
			return std::nullopt;
		}
		const edt::scene_document& scene = edt::scene_of(ports.documents);
		edt::scene_ref::location<const edt::scene_ref::prefab_node> at;
		if (!edt::scene_ref::locate(scene, *ref, at, error)) return std::nullopt;
		entt::registry* reg = ports.registry_of ? ports.registry_of(at.world_name) : nullptr;
		if (!reg) {
			error = cmd::result::failure(cmd::codes::not_found, "that world is not loaded");
			return std::nullopt;
		}
		const entt::entity entity = scn::node_index::get(*reg).find(at.path);
		if (entity == entt::null || !reg->all_of<scn::world_transform>(entity)) {
			error = cmd::result::failure(cmd::codes::not_found, "that node is not in the scene now");
			return std::nullopt;
		}
		aim_target out;
		out.point = glm::vec3(reg->get<scn::world_transform>(entity).world[3]);
		out.name = edt::one_line(shown(ports, at.is_root ? at.world_name : at.owner->name, call), 40);
		return out;
	}

	json::object state_json(const edt::agent_camera& camera, double now)
	{
		const edt::agent_camera_pose& pose = camera.pose();
		return json::object{
			{ "target", json::array{ pose.target.x, pose.target.y, pose.target.z } },
			{ "yaw_degrees", glm::degrees(pose.yaw) },
			{ "pitch_degrees", glm::degrees(pose.pitch) },
			{ "distance", pose.distance },
			{ "fov_degrees", pose.fov },
			{ "rendering", camera.renders(now) },
			{ "rendered", camera.pose_rendered() } };
	}

	std::optional<float> distance_of(const json::object& args, cmd::result& error)
	{
		const json::value* given = args.if_contains("distance");
		if (!given) return std::nullopt;
		const double value = number_of(*given).value_or(-1.0);
		if (!(value >= 0.05 && value <= 10000.0)) {
			error = cmd::result::failure(cmd::codes::invalid_args, "distance is from 0.05 to 10000");
			return std::nullopt;
		}
		return static_cast<float>(value);
	}

	cmd::result aim_command(const std::shared_ptr<edt::agent_camera_ports>& ports, const cmd::call& call)
	{
		const json::object& args = call.args.as_object();
		cmd::result error;
		const std::optional<float> distance = distance_of(args, error);
		if (!error.ok) return error;
		const auto target = target_of(*ports, args, call, error);
		if (!target) return error;
		edt::agent_camera_pose pose = ports->camera.pose();
		pose.target = target->point;
		if (distance) pose.distance = *distance;
		const double now = now_of(*ports);
		ports->camera.set_pose(pose, now);
		ports->camera.note_activity("aims at " + target->name, now);
		return cmd::result::success(state_json(ports->camera, now));
	}

	cmd::result orbit_command(const std::shared_ptr<edt::agent_camera_ports>& ports, const cmd::call& call)
	{
		const json::object& args = call.args.as_object();
		cmd::result error;
		const std::optional<float> distance = distance_of(args, error);
		if (!error.ok) return error;
		const auto degrees = [&args](const char* key) {
			const json::value* given = args.if_contains(key);
			return given ? number_of(*given).value_or(1.0e9) : 0.0;
		};
		const double yaw = degrees("yaw_degrees");
		const double pitch = degrees("pitch_degrees");
		if (std::abs(yaw) > 3600.0 || std::abs(pitch) > 360.0) {
			return cmd::result::failure(cmd::codes::invalid_args, "yaw_degrees is within 3600 and pitch_degrees within 360");
		}
		edt::agent_camera_pose pose = ports->camera.pose();
		// Kept within a half turn each way, so the angle never grows without end.
		constexpr float pi = glm::pi<float>();
		pose.yaw = std::remainder(pose.yaw + glm::radians(static_cast<float>(yaw)), 2.f * pi);
		pose.pitch = std::clamp(pose.pitch + glm::radians(static_cast<float>(pitch)), -k_max_pitch, k_max_pitch);
		if (distance) pose.distance = *distance;
		const double now = now_of(*ports);
		ports->camera.set_pose(pose, now);
		ports->camera.note_activity("orbits", now);
		return cmd::result::success(state_json(ports->camera, now));
	}

	cmd::result state_command(const std::shared_ptr<edt::agent_camera_ports>& ports, const cmd::call&)
	{
		return cmd::result::success(state_json(ports->camera, now_of(*ports)));
	}

	cmd::result capture_command(const std::shared_ptr<edt::agent_camera_ports>& ports, const cmd::call& call)
	{
		const json::object& args = call.args.as_object();
		const double now = now_of(*ports);
		std::string what = "takes a picture";
		if (args.contains("ref") || args.contains("point")) {
			cmd::result error;
			const auto target = target_of(*ports, args, call, error);
			if (!target) return error;
			edt::agent_camera_pose pose = ports->camera.pose();
			// Aimed again only when the target moved: the call is made again while the camera renders (the confirmation layer retries a busy answer
			// for a few seconds), and a new pose each time would never be a rendered one.
			if (pose.target != target->point) {
				pose.target = target->point;
				ports->camera.set_pose(pose, now);
			}
			what += " of " + target->name;
		}
		ports->camera.wake(now);
		ports->camera.note_activity(what, now);
		// The renderer draws the camera on its next frames: a picture of the pose waits for one, and the call is made again.
		if (!ports->camera.pose_rendered()) {
			const std::uint64_t pose = ports->camera.pose_serial();
			if (ports->capture_wait_since < 0.0 || ports->capture_wait_pose != pose) {
				ports->capture_wait_since = now;
				ports->capture_wait_pose = pose;
			}
			if (now - ports->capture_wait_since > ports->capture_patience_seconds) {
				ports->capture_wait_since = -1.0;
				return cmd::result::failure(cmd::codes::failed, "the agent camera did not render a frame (is the editor window hidden?)");
			}
			return cmd::result::failure(cmd::codes::busy, "the agent camera is rendering: call camera.capture again in a moment");
		}
		ports->capture_wait_since = -1.0;
		json::value capture = json::object{ { "viewport", "agent" } };
		for (const char* key : { "width", "height" }) {
			if (const json::value* value = args.if_contains(key)) capture.as_object()[key] = *value;
		}
		// The limits an agent has for viewport.capture hold here too (the bridge applies them only to that command's own calls).
		if (call.from.kind == cmd::origin_kind::agent) {
			if (const std::optional<std::string> refusal = edt::agent_capture::limit_args(capture)) {
				return cmd::result::failure(cmd::codes::invalid_args, *refusal);
			}
		}
		return ports->commands.invoke("viewport.capture", std::move(capture), call.from);
	}

	std::string select_lock_of(const edt::agent_camera_ports& ports)
	{
		return ports.select_lock ? ports.select_lock() : std::string{};
	}

	std::optional<std::string> select_description(const std::shared_ptr<edt::agent_camera_ports>& ports, const cmd::call& call)
	{
		const edt::scene_document& scene = edt::scene_of(ports->documents);
		edt::scene_ref::location<const edt::scene_ref::prefab_node> at;
		cmd::result error;
		if (!edt::scene_ref::locate(scene, call.args.as_object().at("ref"), at, error)) return "This node is gone: nothing will be selected.";
		if (at.is_root || at.path.empty()) return "This is the root of a world: nothing will be selected.";
		const std::string name = edt::one_line(shown(*ports, at.is_root ? at.world_name : at.owner->name, call), 40);
		return "Select \"" + name + "\" in the scene (it replaces what you have selected)";
	}

	cmd::result select_command(const std::shared_ptr<edt::agent_camera_ports>& ports, const cmd::call& call)
	{
		if (const std::string reason = select_lock_of(*ports); !reason.empty()) {
			return cmd::result::failure(cmd::codes::disabled, shown(*ports, reason, call));
		}
		const edt::scene_document& scene = edt::scene_of(ports->documents);
		edt::scene_ref::location<const edt::scene_ref::prefab_node> at;
		cmd::result error;
		if (!edt::scene_ref::locate(scene, call.args.as_object().at("ref"), at, error)) return error;
		if (at.is_root || at.path.empty()) return cmd::result::failure(cmd::codes::invalid_args, "the root of a world cannot be selected");
		if (!ports->select || !ports->select(at.world_name, at.path, at.target)) {
			return cmd::result::failure(cmd::codes::not_found, "that node is not in the world shown in the editor: only the active world's nodes can be selected");
		}
		const double now = now_of(*ports);
		ports->camera.note_activity("selects " + edt::one_line(shown(*ports, at.owner->name, call), 40), now);
		return cmd::result::success(json::object{ { "selected", true } });
	}
}

void edt::register_agent_camera_commands(cmd::command_registry& commands, agent_camera_ports ports, std::vector<registration>& out)
{
	const auto self = std::make_shared<agent_camera_ports>(std::move(ports));
	const std::string ref_property = scene_ref::with_ref(R"("ref":@REF@)");
	const std::string point_property = R"("point":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3,"description":"A place in the world, [x, y, z]."})";
	const std::string distance_property = R"("distance":{"type":"number","minimum":0.05,"maximum":10000,"description":"How far the camera stays from its target."})";

	cmd::command_desc state;
	state.id = "camera.state";
	state.summary = "Where the agent's own camera looks (the person's camera is never moved by an agent) and whether it renders now";
	state.result_schema = json::parse(R"({"type":"object","properties":{"target":{"type":"array","items":{"type":"number"}},"yaw_degrees":{"type":"number"},
		"pitch_degrees":{"type":"number"},"distance":{"type":"number"},"fov_degrees":{"type":"number"},"rendering":{"type":"boolean"},"rendered":{"type":"boolean"}},
		"required":["target","yaw_degrees","pitch_degrees","distance","fov_degrees","rendering","rendered"]})");
	state.mutates = false;
	state.category = cmd::agent_category::read;
	state.invoke = [self](const cmd::call& call) { return state_command(self, call); };

	cmd::command_desc aim;
	aim.id = "camera.aim";
	aim.summary = "Point the agent's camera at a node of the scene (ref from scene.query) or a point, keeping its viewing direction; moves only the agent's camera "
		"(the person's is untouched, nothing is saved in the level) and works in Play too";
	aim.args_schema = json::parse("{\"type\":\"object\",\"properties\":{" + ref_property + "," + point_property + "," + distance_property
		+ "},\"oneOf\":[{\"required\":[\"ref\"]},{\"required\":[\"point\"]}],\"additionalProperties\":false}");
	aim.result_schema = state.result_schema;
	aim.mutates = false;
	aim.category = cmd::agent_category::read;
	aim.invoke = [self](const cmd::call& call) { return aim_command(self, call); };

	cmd::command_desc orbit;
	orbit.id = "camera.orbit";
	orbit.summary = "Turn the agent's camera around its target by these angles (a fly-around is a few calls); pitch stops short of straight up and down";
	orbit.args_schema = json::parse("{\"type\":\"object\",\"properties\":{\"yaw_degrees\":{\"type\":\"number\",\"description\":\"Turn to the right (+) or left (-).\"},"
		"\"pitch_degrees\":{\"type\":\"number\",\"description\":\"Look from higher (+) or lower (-).\"}," + distance_property + "},\"additionalProperties\":false}");
	orbit.result_schema = state.result_schema;
	orbit.mutates = false;
	orbit.category = cmd::agent_category::read;
	orbit.invoke = [self](const cmd::call& call) { return orbit_command(self, call); };

	cmd::command_desc capture;
	capture.id = "camera.capture";
	capture.summary = "A picture through the agent's camera (as viewport.capture of the view \"agent\"), after aiming it at ref or point when given. The camera renders only "
		"on demand: when it was asleep the answer is busy, and the call is made again a moment later";
	capture.args_schema = json::parse("{\"type\":\"object\",\"properties\":{" + ref_property + "," + point_property
		+ ",\"width\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":2048,\"description\":\"The picture is this wide (the camera renders at 960 x 540 and the picture is scaled). Left out: 1280 at most on the longer side.\"},"
		"\"height\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":2048,\"description\":\"The picture is this high; one of the two sizes is enough, the other follows the aspect.\"}},\"additionalProperties\":false}");
	capture.result_schema = json::parse(R"({"type":"object","properties":{"viewport":{"type":"string"},"width":{"type":"integer"},"height":{"type":"integer"},
		"format":{"type":"string"},"png_base64":{"type":"string"}},"required":["viewport","width","height","format","png_base64"]})");
	capture.mutates = false;
	capture.needs_display = true;
	capture.category = cmd::agent_category::read;
	capture.invoke = [self](const cmd::call& call) { return capture_command(self, call); };

	cmd::command_desc select;
	select.id = "camera.select";
	select.summary = "Select a node of the scene (ref from scene.query) in the editor, so the person sees it selected: it replaces what the person has selected, so the "
		"person is asked unless their policy allows it; disabled while Play runs or the editor waits for an answer";
	select.args_schema = json::parse("{\"type\":\"object\",\"properties\":{" + ref_property + "},\"required\":[\"ref\"],\"additionalProperties\":false}");
	select.result_schema = json::parse(R"({"type":"object","properties":{"selected":{"type":"boolean"}},"required":["selected"]})");
	select.mutates = false;
	select.risk = cmd::danger::confirm;
	select.category = cmd::agent_category::read;
	select.enabled = [self] { return select_lock_of(*self).empty(); };
	select.disabled_reason = [self] { return select_lock_of(*self); };
	select.describe = [self](const cmd::call& call) { return select_description(self, call); };
	select.invoke = [self](const cmd::call& call) { return select_command(self, call); };

	for (cmd::command_desc* desc : { &state, &aim, &orbit, &capture, &select }) {
		registration added = commands.add(std::move(*desc));
		if (added.active()) out.push_back(std::move(added));
	}
}
