#include <snk/scene/level/scn_input_displays.h>
#include "scn_view_rows.h"
#include "../scn_ui_rects.h"
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_main_view.h>
#include <snk/scene/level/scn_display_fit.h>
#include <snk/scene/level/scn_display_input.h>
#include <snk/scene/level/scn_display_resize.h>
#include <snk/scene/level/scn_display_source.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/level/scn_world_display.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_geometry_holds.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_spatial.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/render/texture/rnd_render_targets.h>
#include <snk/render/geom/rnd_geometry_desc.h>
#include <snk/common/mem_allocator.h>

#include <entt/entt.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <format>
#include <tuple>
#include <utility>

namespace
{
	// An authored uv_rect shows a part of the whole texture, v up; without one the display shows the camera's viewport.
	void map_to_viewport(scn::input_display& out, const scn::world_display& display, const scn::camera_component& camera,
		const scn::target_size_fn& target_size)
	{
		const glm::vec2 viewport{ camera.m_viewport.size };
		if (!display.uv_rect) {
			out.origin = glm::vec2{ 0.f };
			out.extent = viewport;
			return;
		}
		glm::vec2 texture = viewport;
		glm::vec2 corner{ 0.f };
		if (rnd::render_targets::sized_by_desc(camera.color_targets[0])) {
			if (const auto size = target_size ? target_size(camera.color_targets[0]) : std::nullopt) {
				texture = glm::vec2{ *size };
				corner = glm::vec2{ camera.m_viewport.lefttop };
			}
		}
		const glm::vec4 uv = *display.uv_rect;
		out.origin = { uv.x * texture.x - corner.x, viewport.y - ((uv.y + uv.w) * texture.y - corner.y) };
		out.extent = { uv.z * texture.x, uv.w * texture.y };
	}

	struct surface_memory
	{
		scn::surface_point surface;
		// Kept while the ray runs along the triangle or meets its plane behind the camera.
		glm::vec2 uv{ 0.f };
	};

	const scn::input_display* display_of(std::span<const scn::input_display> displays, const scn::world_context& holder, entt::entity entity)
	{
		const auto found = std::ranges::find_if(displays, [&](const scn::input_display& known) {
			return known.surface && known.holder == &holder && known.entity == entity;
		});
		return found == displays.end() ? nullptr : &*found;
	}

	// The display's left top is uv (0, 1) of its mesh: a mesh counts v from the bottom, a viewport y from the top.
	glm::vec2 pixel_of(const scn::input_display& display, glm::vec2 uv)
	{
		return display.origin + glm::vec2{ uv.x, 1.f - uv.y } * display.extent;
	}

	std::optional<scn::ray> ray_of(entt::registry& reg, entt::entity camera, glm::vec2 point, const glm::ivec4& viewport)
	{
		const glm::vec2 local{ point.x - viewport.x, viewport.y + viewport.w - point.y };
		return scn::ray_from_screen(reg, camera, local, { viewport.z, viewport.w });
	}

	// The viewport of a window camera in the window: its own, else the one of the main view.
	std::optional<glm::ivec4> window_viewport(const entt::registry& reg, entt::entity camera, const glm::ivec4& main_viewport)
	{
		if (!reg.valid(camera) || !reg.all_of<scn::camera_component>(camera) || !scn::is_window_camera(reg, camera)) return std::nullopt;
		const glm::ivec4 own = reg.get<scn::camera_component>(camera).m_viewport;
		return own.z >= 1 && own.w >= 1 ? own : main_viewport;
	}

	bool holds_point(const glm::ivec4& viewport, glm::vec2 point)
	{
		return point.x >= viewport.x && point.y > viewport.y && point.x < viewport.x + viewport.z && point.y <= viewport.y + viewport.w;
	}

	struct uv_layout
	{
		const rnd::driver::BufferElement* position = nullptr;
		const rnd::driver::BufferElement* uv = nullptr;
	};

	uv_layout uv_layout_of(const rnd::geometry_desc& geometry)
	{
		uv_layout out;
		for (const auto& element : geometry.layout) {
			if (element.Name == "position" && element.Type == rnd::driver::SHADER_DATA_TYPE::VEC3_F) out.position = &element;
			if (element.Name == "uv" && element.Type == rnd::driver::SHADER_DATA_TYPE::VEC2_F) out.uv = &element;
		}
		return out;
	}

	// The corners of the triangle a hit names, as scn::uv_at counts them; none without a uv.
	bool read_triangle(const rnd::geometry_desc& geometry, const scn::mesh_view& view, std::uint32_t triangle, scn::surface_point& out)
	{
		const auto [position, uv] = uv_layout_of(geometry);
		const std::size_t stride = geometry.layout.get_stride();
		const std::size_t first = std::size_t{ triangle } * 3 + view.ind_begin % 3;
		if (!position || !uv || stride == 0 || first + 3 > geometry.indices.size()) return false;
		for (std::size_t k = 0; k < 3; ++k) {
			const std::size_t vertex = (view.vx_begin + geometry.indices[first + k]) * stride;
			if (vertex + stride > geometry.vertices.size()) return false;
			std::memcpy(&out.corners[k], geometry.vertices.data() + vertex + position->Offset, sizeof(glm::vec3));
			std::memcpy(&out.uv[k], geometry.vertices.data() + vertex + uv->Offset, sizeof(glm::vec2));
		}
		return true;
	}

	std::shared_ptr<rnd::geometry_desc> geometry_of(const entt::registry& reg, entt::entity entity)
	{
		const auto* holds = reg.ctx().find<scn::geometry_holds>();
		const auto* handle = holds ? holds->find(entity) : nullptr;
		return handle ? handle->get() : nullptr;
	}

	void report_without_uv(scn::world_context& holder, std::span<const entt::entity> without_uv)
	{
		auto& reg = holder.state();
		auto* problems = reg.ctx().find<scn::display_input_problems>();
		if (!problems && without_uv.empty()) return;
		if (!problems) problems = &reg.ctx().emplace<scn::display_input_problems>();
		if (std::ranges::equal(problems->without_uv, without_uv)) return;
		problems->without_uv.assign(without_uv.begin(), without_uv.end());
		problems->rows.clear();
		for (const entt::entity entity : without_uv) {
			problems->rows.push_back(std::format("{} gets no input: its mesh has no uv", scn::detail::display_text(holder, entity)));
		}
	}

	// The uv where `line` meets the plane of the held triangle, outside it too.
	std::optional<glm::vec2> uv_on_plane(const scn::surface_point& surface, const glm::mat4& world, const scn::ray& line)
	{
		const glm::vec3 a{ world * glm::vec4{ surface.corners[0], 1.f } };
		const glm::vec3 ab = glm::vec3{ world * glm::vec4{ surface.corners[1], 1.f } } - a;
		const glm::vec3 ac = glm::vec3{ world * glm::vec4{ surface.corners[2], 1.f } } - a;
		const glm::vec3 normal = glm::cross(ab, ac);
		const float length = glm::length(normal);
		const float facing = glm::dot(glm::normalize(line.direction), normal);
		if (!(length > 0.f) || !(std::abs(facing) > 1e-3f * length)) return std::nullopt;
		const float along = glm::dot(a - line.origin, normal) / facing;
		if (!(along > 0.f) || !std::isfinite(along)) return std::nullopt;
		const glm::vec3 p = line.origin + glm::normalize(line.direction) * along - a;
		const float d00 = glm::dot(ab, ab), d01 = glm::dot(ab, ac), d11 = glm::dot(ac, ac);
		const float d20 = glm::dot(p, ab), d21 = glm::dot(p, ac);
		const float denominator = d00 * d11 - d01 * d01;
		if (!(std::abs(denominator) > 0.f)) return std::nullopt;
		const float v = (d11 * d20 - d01 * d21) / denominator;
		const float w = (d00 * d21 - d01 * d20) / denominator;
		return (1.f - v - w) * surface.uv[0] + v * surface.uv[1] + w * surface.uv[2];
	}
}

std::optional<scn::surface_hit> scn::pick_surface(context_set& set, std::span<const input_display> displays, glm::vec2 point,
	const glm::ivec4& main_viewport, const target_size_fn&)
{
	struct window_view
	{
		world_context* world = nullptr;
		entt::entity camera = entt::null;
		int layer = 0;
		std::size_t order = 0;
	};
	std::pmr::vector<window_view> views(ds::frame_allocator());
	std::size_t cameras = 0;
	set.for_each([&](world_context& world) { cameras += world.state().view<const camera_component>().size(); });
	views.reserve(cameras);
	set.for_each([&](world_context& world) {
		if (!world.extract()) return;
		const auto& reg = world.state();
		for (auto [entity, camera] : reg.view<const camera_component>().each()) {
			const auto viewport = window_viewport(reg, entity, main_viewport);
			if (viewport && holds_point(*viewport, point)) views.push_back({ &world, entity, camera.layer, views.size() });
		}
	});
	// The upper layer lies over the lower ones; of one layer the later one.
	std::ranges::sort(views, [](const window_view& a, const window_view& b) { return std::tie(a.layer, a.order) > std::tie(b.layer, b.order); });
	for (const window_view& view : views) {
		auto& reg = view.world->state();
		const auto line = ray_of(reg, view.camera, point, *window_viewport(reg, view.camera, main_viewport));
		if (!line) continue;
		const std::optional<ray_hit> hit = raycast_closest(reg, *line, ray_filter{});
		if (!hit) continue;
		const input_display* display = display_of(displays, *view.world, hit->entity);
		// The back of a monitor is no screen: it takes the click from what is behind, and gives it to nobody.
		if (!display || hit->back_face) return std::nullopt;
		surface_hit out{ .display = *display, .at = {}, .surface = {} };
		out.surface.entity = hit->entity;
		out.surface.camera = view.camera;
		const auto geometry = geometry_of(reg, hit->entity);
		const auto* mesh = reg.try_get<mesh_component>(hit->entity);
		if (!geometry || !mesh) return std::nullopt;
		out.surface.geometry = geometry;
		out.surface.view = mesh->mesh;
		const std::optional<glm::vec2> uv = uv_at(reg, *hit);
		if (!uv || !read_triangle(*geometry, mesh->mesh, hit->triangle, out.surface)) return std::nullopt;
		out.surface.at_uv = *uv;
		out.at = pixel_of(out.display, *uv);
		const bool inside = uv->x >= 0.f && uv->y >= 0.f && uv->x <= 1.f && uv->y <= 1.f && out.at.x >= 0.f && out.at.y >= 0.f
			&& out.at.x < out.display.viewport.x && out.at.y < out.display.viewport.y;
		return inside ? std::optional{ std::move(out) } : std::nullopt;
	}
	return std::nullopt;
}

void scn::hold_surface(world_context& holder, const surface_point& surface)
{
	holder.state().ctx().insert_or_assign(surface_memory{ surface, surface.at_uv });
}

std::optional<scn::surface_hit> scn::follow_surface(context_set& set, std::span<const input_display> displays, const world_context& holder,
	entt::entity entity, glm::vec2 point, const glm::ivec4& main_viewport, const target_size_fn&)
{
	world_context* world = set.find(holder.get_name());
	if (!world) return std::nullopt;
	auto& reg = world->state();
	auto* memory = reg.ctx().find<surface_memory>();
	const input_display* display = display_of(displays, holder, entity);
	if (!memory || !display || memory->surface.entity != entity || !reg.valid(entity)) return std::nullopt;
	const auto geometry = geometry_of(reg, entity);
	const auto* mesh = reg.try_get<mesh_component>(entity);
	const auto* transform = reg.try_get<world_transform>(entity);
	const auto viewport = window_viewport(reg, memory->surface.camera, main_viewport);
	const mesh_view& held = memory->surface.view;
	if (!geometry || geometry != memory->surface.geometry.lock() || !mesh || !transform || !viewport
		|| mesh->mesh.vx_begin != held.vx_begin || mesh->mesh.ind_begin != held.ind_begin || mesh->mesh.ind_end != held.ind_end) {
		return std::nullopt;
	}
	if (const auto line = ray_of(reg, memory->surface.camera, point, *viewport)) {
		if (const auto uv = uv_on_plane(memory->surface, transform->world, *line)) memory->uv = *uv;
	}
	surface_hit out{ .display = *display, .at = {}, .surface = memory->surface };
	out.at = pixel_of(out.display, memory->uv);
	return out;
}

glm::vec2 scn::to_layout_pixels(world_context& world, entt::entity camera, glm::vec2 at)
{
	auto& reg = world.state();
	if (reg.view<ui_root>().empty()) return at;
	const detail::ui_world_order order = detail::walk_ui_world(reg);
	const auto base = detail::ui_layout_base_of(reg, order);
	if (!base || order.camera == camera) return at;
	const glm::vec2 from{ reg.get<camera_component>(camera).m_viewport.size };
	const glm::vec2 to{ reg.get<camera_component>(order.camera).m_viewport.size };
	if (from.x <= 0.f || from.y <= 0.f) return at;
	const detail::ui_view shown = detail::ui_view_of(reg, camera, base->size);
	const detail::ui_view laid = detail::ui_view_of(reg, order.camera, base->size);
	return (shown.origin + at / from * shown.size - laid.origin) / laid.size * to;
}

std::size_t scn::count_input_displays(context_set& set)
{
	std::size_t count = 0;
	set.for_each([&count](world_context& world) {
		count += world.state().view<const display_input>().size();
	});
	return count;
}

void scn::collect_input_displays(context_set& set, const glm::ivec2& main_view_size, const target_size_fn& target_size,
	std::pmr::vector<input_display>& out)
{
	set.for_each([&](world_context& holder) {
		if (!holder.extract()) return;
		auto& reg = holder.state();
		const auto first = static_cast<std::ptrdiff_t>(out.size());
		std::pmr::vector<entt::entity> without_uv(ds::frame_allocator());
		without_uv.reserve(reg.view<const display_input>().size());
		for (auto [entity, display, input] : reg.view<const world_display, const display_input>(entt::exclude<hidden_component>).each()) {
			const bool surface = display.output == display_output::object;
			const bool pointer = input.mode == display_input_mode::pointer;
			if (!pointer && (surface || !input.modal_to_world)) continue;
			if (surface) {
				const auto geometry = geometry_of(reg, entity);
				if (geometry && !uv_layout_of(*geometry).uv) {
					without_uv.push_back(entity);
					continue;
				}
			}
			const display_source source = find_display_source(set, holder, entity, display);
			if (!source.world || source.camera == entt::null || !source.world->extract()) continue;
			const auto& camera = source.world->state().get<camera_component>(source.camera);
			if (camera.m_viewport.size.x < 1 || camera.m_viewport.size.y < 1) continue;
			input_display& found = out.emplace_back();
			found.world = source.world;
			found.holder = &holder;
			found.entity = entity;
			found.camera = source.camera;
			found.viewport = camera.m_viewport.size;
			found.pointer = pointer;
			found.surface = surface;
			map_to_viewport(found, display, camera, target_size);
			if (surface) continue;
			found.rect = display_rect(display.anchors.value_or(display_anchors{}), main_view_size,
				display_scale(reg.try_get<display_fit>(entity), static_cast<float>(main_view_size.y), set.system_ui_scale()));
			found.z = display.z;
			found.modal = input.modal_to_world;
		}
		report_without_uv(holder, without_uv);
		// As the overlays of one world are taken: by the index of the entity.
		std::ranges::sort(out.begin() + first, out.end(), {}, [](const input_display& known) { return entt::to_entity(known.entity); });
	});
	// Stable and in place, as rnd::sort_overlays_by_z.
	for (auto it = out.begin(); it != out.end(); ++it) {
		const auto place = std::upper_bound(out.begin(), it, it->z, [](std::int32_t z, const input_display& known) { return z < known.z; });
		if (place != it) std::rotate(place, it, it + 1);
	}
}
