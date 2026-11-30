#pragma once
#include <glm/glm.hpp>
#include <entt/entity/fwd.hpp>

#include <cstdint>
#include <string>
#include <string_view>

namespace edt
{
	// Marker of the agent's camera entity (#1513): the editor's second camera, apart from the person's. Registered as editor only,
	// so a snapshot of the level never writes it.
	struct agent_camera_tag {};

	// Where the agent's camera looks: `target` is the pivot, the camera sits `distance` behind it along the view direction
	// (the same shape as the person's camera: position + rotation * (0, 0, distance)).
	struct agent_camera_pose
	{
		glm::vec3 target{ 0.f };
		float yaw = 0.6f;
		float pitch = -0.5f;
		float distance = 6.f;
		float fov = 60.f;
		float near_distance = 0.05f;
		float far_distance = 2000.f;
	};

	// The agent's camera (#1513). Its pose is editor state (never in the level, the undo history or the person's camera). It is rendered only on
	// demand: for a while after the agent used it, and while the viewport shows it; otherwise its viewport is empty and the renderer skips it.
	class agent_camera
	{
	public:
		static constexpr std::string_view RT_TAG = "memory://__agent_camera_rt";
		static constexpr double k_warm_seconds = 5.0;
		static constexpr double k_activity_seconds = 4.0;
		static constexpr glm::ivec2 k_capture_size{ 960, 540 };

		const agent_camera_pose& pose() const { return m_pose; }
		// A new pose; the camera renders from now on for k_warm_seconds, so a capture that follows sees it.
		void set_pose(const agent_camera_pose& pose, double now);
		// Keeps it rendering for k_warm_seconds (a capture is coming).
		void wake(double now);
		// The viewport shows it this frame, at this size in pixels.
		void request_view(glm::ivec2 pixels);
		bool renders(double now) const;
		std::uint64_t pose_serial() const { return m_serial; }
		// What the agent just did, for the indicator: empty after k_activity_seconds. `text` is already one short line.
		void note_activity(std::string text, double now);
		std::string activity(double now) const;

		// Once a frame, on the registry the viewport shows: makes the entity when it is needed and missing (a rebuilt world has none), puts the
		// pose on it and sizes its viewport (empty while it does not render). Without a registry, nothing.
		void tick(entt::registry* reg, double now);
		// Seconds on a clock that only moves forward: what `now` is in production.
		static double now_seconds();
		// The camera entity of `reg`, or null.
		static entt::entity find(entt::registry& reg);
		// A rendered frame of the pose since it last changed: a capture is not of an older pose.
		bool pose_rendered() const { return m_rendered_serial == m_serial; }

	private:
		agent_camera_pose m_pose;
		std::uint64_t m_serial = 1;
		std::uint64_t m_applied_serial = 0;
		std::uint64_t m_rendered_serial = 0;
		double m_awake_until = -1.0;
		glm::ivec2 m_view_pixels{ 0 };
		std::string m_activity;
		double m_activity_until = -1.0;
	};

	// The matrix of a pose: pivot + rotation * (0, 0, distance), as the person's camera builds it.
	glm::mat4 agent_camera_matrix(const agent_camera_pose& pose);
}
