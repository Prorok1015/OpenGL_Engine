#pragma once
#include <glm/glm.hpp>
#include <entt/entity/fwd.hpp>

#include <cstdint>
#include <span>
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
		// Whether the last tick had a world to put the camera in: without one no picture comes.
		bool has_world() const { return !m_no_world; }
		// A picture is on the way: asked a short while ago. A window that draws nothing does not keep a caller waiting.
		bool coming(double now) const { return has_world() && renders(now) && !pose_rendered() && now - m_asked_at < k_warm_seconds; }
		std::uint64_t pose_serial() const { return m_serial; }
		// What the agent just did, for the indicator: empty after k_activity_seconds. `text` is already one short line.
		void note_activity(std::string text, double now);
		std::string activity(double now) const;

		// Once a frame. `shown` is the registry the viewport shows: it gets the entity when it is needed and missing (a rebuilt world has
		// none), the pose and a viewport (empty while the camera does not render). `all` are the registries of every world: the camera in
		// any other one (the world was left, Play started) gets an empty viewport, so only one agent camera renders. Null `shown`: nothing is made.
		void tick(entt::registry* shown, std::span<entt::registry* const> all, double now);
		// Called after every render pass of the frame loop (a frame stage). A pose and a viewport count as rendered only once a pass has run after
		// they were set: a frame the renderer did not draw (a minimised window) is not a picture of them.
		void note_frame_rendered() { ++m_frames; }
		// True once after the camera fell asleep: its render targets can be given back (they are made again when it wakes).
		bool take_slept();
		// Seconds on a clock that only moves forward: what `now` is in production.
		static double now_seconds();
		// The camera entity of `reg`, or null.
		static entt::entity find(entt::registry& reg);
		// A rendered frame of the pose since it last changed: a capture is not of an older pose.
		bool pose_rendered() const { return m_rendered_serial == m_serial && m_rendered_size == m_last_size && m_last_size.x > 0; }
		// The names of the textures it renders into.
		static constexpr std::string_view k_target_names[] = { "__agent_camera_rt", "__agent_depth_rt", "__agent_tp_accum_rt", "__agent_tp_reveal_rt" };

	private:
		agent_camera_pose m_pose;
		std::uint64_t m_serial = 1;
		std::uint64_t m_applied_serial = 0;
		std::uint64_t m_rendered_serial = 0;
		double m_awake_until = -1.0;
		glm::ivec2 m_view_pixels{ 0 };
		glm::ivec2 m_last_size{ 0 };
		glm::ivec2 m_rendered_size{ 0 };
		entt::registry* m_tracked = nullptr;
		std::uint64_t m_frames = 0;
		std::uint64_t m_set_at_frame = 0;
		bool m_was_rendering = false;
		bool m_no_world = false;
		double m_asked_at = 0.0;
		bool m_slept = false;
		std::string m_activity;
		double m_activity_until = -1.0;
	};

	// The matrix of a pose: pivot + rotation * (0, 0, distance), as the person's camera builds it.
	glm::mat4 agent_camera_matrix(const agent_camera_pose& pose);
}
