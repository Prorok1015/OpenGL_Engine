#pragma once
#include <snk/model_codec/res_tag.h>
#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
#include <entt/entity/fwd.hpp>
#include <string_view>

namespace scn { class component_catalog; }

namespace edt {

	// What the editor puts on the cameras of a world: its own cameras are left out of a snapshot whole, the mark of a window
	// camera is only not saved. Does nothing for a catalog that has them.
	void register_camera_components(scn::component_catalog& catalog);

	// Marker component — distinguishes editor camera entity from scene cameras
	struct editor_camera_tag {};

	// Persistent state (survives hot-reload)
	struct editor_camera_state {
		// The default pose is the identity matrix (position + rotation * (0, 0, distance)): the camera
		// renders from the origin until it moves, and the pose rebuilt after a world reload is the same.
		// The orbit pivot sits `distance` in front of it so zoom and orbit work from the first input.
		glm::vec3 position      { 0.f, 0.f, -1.f };
		glm::vec3 rotation      { 0.f, 0.f, 0.f };            // pitch/yaw/roll radians
		float     distance      = 1.f;
		float     movement_speed  = 3.f;
		float     rotating_speed  = glm::radians(90.f);
		float     fov             = 60.f;
		float     near_distance   = 0.01f;
		float     far_distance    = 1000.f;

		// Render target tag for editor camera
		static constexpr std::string_view RT_TAG = "memory://__editor_camera_rt";
	};

	// Copies the pose of the editor camera entity of `reg` into `state` (no-op when there is none).
	void save_camera_state(entt::registry& reg, editor_camera_state& state);
	// Replaces the editor camera entity of `reg` with one built from `state`. The mouse controller starts switched off:
	// only the panel that is the one under the mouse switches it on (set_editor_camera_input), so a game camera or
	// another panel never shares its input (#545).
	void inject_camera(entt::registry& reg, const editor_camera_state& state);
	// Lets the editor camera of `reg` read the mouse (true) or not.
	void set_editor_camera_input(entt::registry& reg, bool enabled);

	// Whether the person's camera takes the mouse of the Scene view; not while an agent drives the game (#2252).
	constexpr bool editor_camera_takes_input(bool view_takes_input, bool agent_view, bool agent_drives, bool click_allows)
	{
		return view_takes_input && !agent_view && !agent_drives && click_allows;
	}

} // namespace edt
