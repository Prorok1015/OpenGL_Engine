#include "edt_viewport_lights.h"
#include "edt_light_shapes.h"
#include "edt_registry_token.h"
#include "edt_transform_gizmo.hpp"
#include "edt_ui_metrics.h"
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/scn_light_direction.h>
#include <snk/scene/scn_local_lights.h>
#include <snk/scene/scn_model.h>
#include <entt/entity/registry.hpp>
#include <glm/gtc/constants.hpp>
#include <imgui.h>
#include <algorithm>
#include <cmath>

namespace
{
	namespace shapes = edt::light_shapes;

	constexpr float k_icon_radius = 7.f;
	constexpr float k_handle_radius = 5.f;

	struct painter
	{
		const edt::light_frame& frame;
		ImDrawList& list;
		glm::mat4 view_projection;

		bool project(const glm::vec3& point, ImVec2& out) const
		{
			return edt::world_to_screen(point, view_projection, frame.image_position.x, frame.image_position.y,
				frame.image_size.x, frame.image_size.y, out);
		}

		void lines(const std::vector<shapes::polyline>& outline, ImU32 color) const
		{
			for (const shapes::polyline& line : outline) {
				for (std::size_t i = 1; i < line.size(); ++i) {
					ImVec2 from, to;
					if (project(line[i - 1], from) && project(line[i], to)) list.AddLine(from, to, color, edt::dpi_px(1.f));
				}
			}
		}

		// True while the pointer holds it; `pressed` on the frame it took it.
		bool button(const char* id, ImVec2 centre, float radius, bool& hovered, bool& pressed) const
		{
			ImGui::SetCursorScreenPos({ centre.x - radius, centre.y - radius });
			ImGui::InvisibleButton(id, { radius * 2.f, radius * 2.f });
			hovered = ImGui::IsItemHovered();
			pressed = ImGui::IsItemActivated();
			return ImGui::IsItemActive();
		}
	};

	enum class light_kind { point, spot, directional };

	void icon_strokes(const painter& paint, ImVec2 at, light_kind kind, ImU32 color, float wider)
	{
		const float radius = edt::dpi_px(k_icon_radius);
		paint.list.AddCircle(at, radius * 0.6f, color, 0, edt::dpi_px(1.5f) + wider);
		if (kind == light_kind::spot) {
			paint.list.AddTriangle({ at.x, at.y + radius * 0.6f }, { at.x - radius * 0.7f, at.y + radius * 1.6f },
				{ at.x + radius * 0.7f, at.y + radius * 1.6f }, color, edt::dpi_px(1.f) + wider);
			return;
		}
		const int rays = kind == light_kind::directional ? 8 : 4;
		for (int i = 0; i < rays; ++i) {
			const float angle = glm::pi<float>() * 2.f * static_cast<float>(i) / static_cast<float>(rays) + glm::pi<float>() / 4.f;
			const ImVec2 out{ std::cos(angle), std::sin(angle) };
			paint.list.AddLine({ at.x + out.x * radius * 0.9f, at.y + out.y * radius * 0.9f },
				{ at.x + out.x * radius * 1.4f, at.y + out.y * radius * 1.4f }, color, edt::dpi_px(1.f) + wider);
		}
	}

	// Over a shadow of the window's colour: the scene behind may be of any brightness.
	void icon(const painter& paint, ImVec2 at, light_kind kind, ImU32 color)
	{
		icon_strokes(paint, at, kind, ImGui::GetColorU32(ImGuiCol_WindowBg), edt::dpi_px(2.f));
		icon_strokes(paint, at, kind, color, 0.f);
	}

	glm::vec3 aimed(const glm::vec4& direction, const glm::mat4& world)
	{
		const glm::vec3 turned{ scn::light_direction_in_world(direction, world) };
		return glm::length(turned) > 0.f ? glm::normalize(turned) : glm::vec3{ 0, -1, 0 };
	}
}

void edt::viewport_lights::cancel(entt::registry* world)
{
	if (world && active() && registry_token(*world) == m_world && world->valid(m_entity)) {
		if (auto* light = world->try_get<scn::point_light>(m_entity)) light->range = m_start.range;
		if (auto* light = world->try_get<scn::spot_light>(m_entity)) {
			light->range = m_start.range;
			light->inner_angle = m_start.inner;
			light->outer_angle = m_start.outer;
		}
	}
	m_handle = handle::none;
	m_entity = entt::null;
}

bool edt::viewport_lights::drag(const light_frame& frame, const write_change& write)
{
	entt::registry& reg = frame.world;
	if (!frame.editable || ImGui::IsKeyPressed(ImGuiKey_Escape, false) || m_entity != frame.primary
		|| registry_token(reg) != m_world || !reg.valid(m_entity) || !reg.all_of<scn::world_transform>(m_entity)) {
		cancel(&reg);
		return false;
	}
	auto* point = reg.try_get<scn::point_light>(m_entity);
	auto* spot = reg.try_get<scn::spot_light>(m_entity);
	if (!point && !spot) {
		cancel(&reg);
		return false;
	}
	const glm::mat4& node = reg.get<scn::world_transform>(m_entity).world;
	const glm::vec3 position{ node[3] };
	const ImVec2 mouse = ImGui::GetIO().MousePos;
	if (ImGui::IsMousePosValid()) {
		const scn::ray ray = scn::ray_from_screen(frame.view, frame.projection,
			{ mouse.x - frame.image_position.x, mouse.y - frame.image_position.y }, frame.image_size);
		const glm::vec3 forward = -glm::vec3{ glm::inverse(frame.view)[2] };
		if (point) {
			if (const auto range = shapes::dragged_radius(ray, position, forward)) point->range = *range;
		} else if (m_handle == handle::range) {
			if (const auto range = shapes::dragged_range(ray, position, aimed({ 0, 0, -1, 0 }, node))) spot->range = *range;
		} else if (const auto angle = shapes::dragged_angle(ray, position, aimed({ 0, 0, -1, 0 }, node), m_side)) {
			if (m_handle == handle::outer) {
				spot->outer_angle = std::max(*angle, shapes::k_min_outer);
				spot->inner_angle = std::min(spot->inner_angle, spot->outer_angle);
			} else {
				spot->inner_angle = std::min(*angle, spot->outer_angle);
			}
		}
	}
	if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) return false;

	light_change change;
	const auto* id = reg.try_get<scn::node_id_component>(m_entity);
	if (id) change.path = id->path;
	const float range = point ? point->range : spot->range;
	if (range != m_start.range) change.range = range;
	if (spot && spot->inner_angle != m_start.inner) change.inner_angle = spot->inner_angle;
	if (spot && spot->outer_angle != m_start.outer) change.outer_angle = spot->outer_angle;
	const bool changed = change.range || change.inner_angle || change.outer_angle;
	if (changed && !(write && write(change))) {
		cancel(&reg);
		return false;
	}
	m_handle = handle::none;
	m_entity = entt::null;
	return changed;
}

std::optional<std::vector<std::uint64_t>> edt::viewport_lights::draw(const light_frame& frame, const write_change& write,
	const std::function<void()>& on_grab)
{
	// A write rebuilds nothing of a light today, but it may: the rest is drawn from the next frame on.
	if (active() && drag(frame, write)) return std::nullopt;

	entt::registry& reg = frame.world;
	const painter paint{ frame, *ImGui::GetWindowDrawList(), frame.projection * frame.view };
	const glm::mat4 camera = glm::inverse(frame.view);
	const glm::vec3 eye{ camera[3] };
	const glm::vec3 camera_right = glm::normalize(glm::vec3{ camera[0] });
	const ImU32 idle = ImGui::GetColorU32(ImGuiCol_Text);
	const ImU32 selected = ImGui::ColorConvertFloat4ToU32(frame.colors.warning);
	const ImU32 hot = ImGui::ColorConvertFloat4ToU32(frame.colors.info);
	std::optional<std::vector<std::uint64_t>> clicked;

	paint.list.PushClipRect({ frame.image_position.x, frame.image_position.y },
		{ frame.image_position.x + frame.image_size.x, frame.image_position.y + frame.image_size.y }, true);
	const ImVec2 cursor = ImGui::GetCursorScreenPos();

	const auto mark = [&](entt::entity entity, const glm::vec3& position, light_kind kind) {
		ImVec2 at;
		if (reg.all_of<scn::hidden_component>(entity) || !paint.project(position, at)) return;
		bool hovered = false, pressed = false;
		// The selected node has its transform gizmo there.
		const auto* id = reg.try_get<scn::node_id_component>(entity);
		if (entity != frame.primary && id && !id->path.empty()) {
			ImGui::PushID(static_cast<int>(entt::to_integral(entity)));
			paint.button("##light", at, edt::dpi_px(k_icon_radius), hovered, pressed);
			ImGui::PopID();
			if (pressed) clicked = id->path;
		}
		icon(paint, at, kind, hovered ? hot : entity == frame.primary ? selected : idle);
	};
	for (const auto [entity, light, node] : reg.view<scn::point_light, scn::world_transform>().each()) {
		mark(entity, glm::vec3{ node.world[3] }, light_kind::point);
	}
	for (const auto [entity, light, node] : reg.view<scn::spot_light, scn::world_transform>().each()) {
		mark(entity, glm::vec3{ node.world[3] }, light_kind::spot);
	}
	// Where the node of a directional light stands means nothing, often inside a model: marked only while selected.
	if (frame.primary != entt::null && reg.valid(frame.primary) && reg.all_of<scn::directional_light, scn::world_transform>(frame.primary)) {
		mark(frame.primary, glm::vec3{ reg.get<scn::world_transform>(frame.primary).world[3] }, light_kind::directional);
	}

	const entt::entity primary = frame.primary;
	if (primary != entt::null && reg.valid(primary) && reg.all_of<scn::world_transform>(primary)) {
		const glm::mat4& node = reg.get<scn::world_transform>(primary).world;
		const glm::vec3 position{ node[3] };

		const auto knob = [&](handle which, const char* name, const glm::vec3& point) {
			ImVec2 at;
			if (!frame.editable || !paint.project(point, at)) return;
			bool hovered = false, pressed = false;
			const bool held = paint.button(name, at, edt::dpi_px(k_handle_radius + 2.f), hovered, pressed);
			paint.list.AddCircleFilled(at, edt::dpi_px(k_handle_radius), hovered || held ? hot : selected);
			if (!pressed || active()) return;
			if (on_grab) on_grab();
			m_handle = which;
			m_entity = primary;
			m_world = registry_token(reg);
			if (const auto* light = reg.try_get<scn::point_light>(primary)) m_start = { light->range, 0.f, 0.f };
			if (const auto* light = reg.try_get<scn::spot_light>(primary)) {
				m_start = { light->range, light->inner_angle, light->outer_angle };
				const glm::vec3 axis = aimed({ 0, 0, -1, 0 }, node);
				m_side = shapes::side_of(axis, eye - position, camera_right);
			}
		};

		ImGui::PushID("light_handles");
		if (const auto* light = reg.try_get<scn::point_light>(primary)) {
			paint.lines(shapes::sphere(position, light->range), selected);
			knob(handle::range, "##range", position + camera_right * light->range);
		}
		if (const auto* light = reg.try_get<scn::spot_light>(primary)) {
			const glm::vec3 axis = aimed({ 0, 0, -1, 0 }, node);
			// The side stays where it was while a handle is held, or the handle would run from the mouse.
			const glm::vec3 side = active() ? m_side : shapes::side_of(axis, eye - position, camera_right);
			const float outer = std::clamp(light->outer_angle, shapes::k_min_outer, shapes::k_max_angle);
			const float inner = std::clamp(light->inner_angle, 0.f, outer);
			paint.lines(shapes::cone(position, axis, light->range, outer), selected);
			paint.lines(shapes::cone(position, axis, light->range, inner), idle);
			knob(handle::range, "##range", position + axis * light->range);
			knob(handle::outer, "##outer", shapes::cone_point(position, axis, side, light->range, outer));
			knob(handle::inner, "##inner", shapes::cone_point(position, axis, side, light->range, -inner));
		}
		if (const auto* light = reg.try_get<scn::directional_light>(primary)) {
			// The same size on screen at any distance.
			paint.lines(shapes::arrow(position, aimed(light->direction, node), glm::distance(eye, position) * 0.15f), selected);
		}
		ImGui::PopID();
	}

	ImGui::SetCursorScreenPos(cursor);
	paint.list.PopClipRect();
	return clicked;
}
