#include "edt_agent_camera.h"

#include <snk/common/eng_transform_3d.hpp>
#include <snk/model_codec/res_tag.h>
#include <snk/scene/level/scn_camera_marks.h>
#include <snk/scene/level/scn_world.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_model.h>

#include <entt/entt.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtx/quaternion.hpp>

#include <chrono>
#include <span>
#include <utility>

glm::mat4 edt::agent_camera_matrix(const agent_camera_pose& pose)
{
	const glm::mat4 orientation = glm::toMat4(glm::quat(glm::vec3(pose.pitch, pose.yaw, 0.f)));
	return glm::translate(glm::mat4(1.f), pose.target) * orientation * glm::translate(glm::mat4(1.f), glm::vec3(0.f, 0.f, pose.distance));
}

void edt::agent_camera::set_pose(const agent_camera_pose& pose, double now)
{
	m_asked_at = now;
	m_pose = pose;
	++m_serial;
	wake(now);
}

void edt::agent_camera::wake(double now)
{
	// What it rendered before it slept is an older picture of the scene: a capture waits for a frame rendered after this.
	if (!renders(now)) m_rendered_serial = 0;
	if (!renders(now)) m_asked_at = now;
	m_awake_until = now + k_warm_seconds;
}

void edt::agent_camera::request_view(glm::ivec2 pixels)
{
	m_view_pixels = pixels;
}

bool edt::agent_camera::renders(double now) const
{
	return m_view_pixels.x > 0 || now < m_awake_until;
}

void edt::agent_camera::note_activity(std::string text, double now)
{
	m_activity = std::move(text);
	m_activity_until = now + k_activity_seconds;
}

std::string edt::agent_camera::activity(double now) const
{
	return now < m_activity_until ? m_activity : std::string{};
}

double edt::agent_camera::now_seconds()
{
	return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

entt::entity edt::agent_camera::find(entt::registry& reg)
{
	for (const auto ent : reg.view<agent_camera_tag>()) return ent;
	return entt::null;
}

bool edt::agent_camera::take_slept()
{
	return std::exchange(m_slept, false);
}

void edt::agent_camera::tick(entt::registry* shown_reg, std::span<entt::registry* const> all, double now)
{
	const glm::ivec2 shown = m_view_pixels;
	m_view_pixels = glm::ivec2{ 0 };
	const bool wanted = shown.x > 0 || now < m_awake_until;
	if (m_was_rendering && !wanted) {
		m_slept = true;
		m_rendered_serial = 0;
	}
	m_was_rendering = wanted;

	for (entt::registry* other : all) {
		if (other == nullptr || other == shown_reg) continue;
		if (const entt::entity cam = find(*other); cam != entt::null) {
			other->get<scn::camera_component>(cam).m_viewport.size = glm::ivec2{ 0 };
		}
	}
	m_no_world = shown_reg == nullptr;
	if (!shown_reg) return;
	// What is known of the camera is of the registry it was in: another registry has none of it (the pose is applied again, nothing
	// rendered yet, the viewport is not what it was).
	if (shown_reg != m_tracked) {
		m_tracked = shown_reg;
		m_applied_serial = 0;
		m_rendered_serial = 0;
		m_last_size = glm::ivec2{ 0 };
		m_rendered_size = glm::ivec2{ 0 };
	}
	entt::registry& reg = *shown_reg;
	entt::entity cam = find(reg);
	if (cam == entt::null) {
		if (!wanted) return;
		cam = reg.create();
		reg.emplace<agent_camera_tag>(cam);
		reg.emplace<scn::tool_camera>(cam);
		scn::camera_component component;
		component.near_distance = m_pose.near_distance;
		component.far_distance = m_pose.far_distance;
		component.color_targets.push_back(res::tag(res::tag::memory, k_target_names[0]));
		component.depth_target = res::tag(res::tag::memory, k_target_names[1]);
		component.tp_accum_target = res::tag(res::tag::memory, k_target_names[2]);
		component.tp_reveal_target = res::tag(res::tag::memory, k_target_names[3]);
		component.m_viewport.size = glm::ivec2{ 0 };
		reg.emplace<scn::camera_component>(cam, component);
		reg.emplace<scn::name_component>(cam, "Agent Camera");
		reg.emplace<scn::depth_level>(cam);
		m_applied_serial = 0;
		m_rendered_serial = 0;
		m_last_size = glm::ivec2{ 0 };
		m_rendered_size = glm::ivec2{ 0 };
	}
	auto& component = reg.get<scn::camera_component>(cam);
	// A render pass ran after the pose and the viewport were set, and nothing changed since: that frame is a picture of them.
	if (component.m_viewport.size != glm::ivec2{ 0 } && component.m_viewport.size == m_last_size && m_applied_serial == m_serial
		&& m_frames > m_set_at_frame) {
		m_rendered_serial = m_serial;
		m_rendered_size = component.m_viewport.size;
	}
	if (m_applied_serial != m_serial) {
		const glm::mat4 matrix = agent_camera_matrix(m_pose);
		component.fov = m_pose.fov;
		component.near_distance = m_pose.near_distance;
		component.far_distance = m_pose.far_distance;
		reg.emplace_or_replace<scn::local_transform>(cam, scn::local_transform{ matrix });
		// No parent and no transform_updated for it: the world matrix is set here, or the render camera would stay at the origin.
		reg.emplace_or_replace<scn::world_transform>(cam, scn::world_transform{ matrix });
		m_applied_serial = m_serial;
		m_set_at_frame = m_frames;
	}
	const glm::ivec2 size = !wanted ? glm::ivec2{ 0 } : shown.x > 0 ? shown : k_capture_size;
	if (size != m_last_size) m_set_at_frame = m_frames;
	component.m_viewport.size = size;
	m_last_size = size;
}
