#include "edt_placement.h"
#include "edt_scene_document.h"
#include <snk/render/geom/rnd_geometry_desc.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/scn_geometry_holds.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_spatial.h>
#include <entt/entity/registry.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace
{
	constexpr int k_max_ancestors = 256;

	bool finite(const glm::vec3& value)
	{
		return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
	}

	bool belongs_to(const entt::registry& world, entt::entity entity, std::uint64_t node_id)
	{
		for (int hops = 0; hops < k_max_ancestors && entity != entt::null && world.valid(entity); ++hops) {
			const auto* id = world.try_get<scn::node_id_component>(entity);
			if (id && !id->path.empty() && id->path.front() == node_id) return true;
			const auto* parent = world.try_get<scn::parent_component>(entity);
			entity = parent ? parent->parent : entt::entity{ entt::null };
		}
		return false;
	}

	void expand_by_mesh(ds::aabb3& box, const rnd::geometry_desc& geometry, const scn::mesh_view& view, const glm::mat4& place)
	{
		const auto position = std::ranges::find_if(geometry.layout, [](const auto& element) {
			return element.Name == "position" && element.Type == rnd::driver::SHADER_DATA_TYPE::VEC3_F;
		});
		if (position == geometry.layout.end()) return;
		const std::size_t stride = geometry.layout.get_stride();
		for (std::size_t vertex = view.vx_begin; vertex < view.vx_end; ++vertex) {
			const std::size_t at = vertex * stride + position->Offset;
			if (at + sizeof(glm::vec3) > geometry.vertices.size()) return;
			glm::vec3 local;
			std::memcpy(&local, geometry.vertices.data() + at, sizeof(glm::vec3));
			const glm::vec3 placed{ place * glm::vec4(local, 1.f) };
			if (finite(placed)) ds::expand(box, placed);
		}
	}
}

std::optional<glm::vec3> edt::placement_position(entt::registry& world, const pick_point& point)
{
	if (!(point.image_size.x > 0.f) || !(point.image_size.y > 0.f)) return std::nullopt;
	const scn::ray line = scn::ray_from_screen(point.view, point.projection, point.pixel, point.image_size);
	// ray_from_screen answers a default ray when it fails: only a finite, unit direction is a ray of this pixel.
	if (!finite(line.origin) || !finite(line.direction) || std::abs(glm::length(line.direction) - 1.f) > 1e-3f) return std::nullopt;

	scn::ray_filter filter;
	filter.mask = ~scn::spatial_mask{ k_editor_helper_layer };
	filter.max_distance = k_placement_reach;
	float distance = k_placement_distance;
	if (const auto hit = scn::raycast_closest(world, line, filter)) {
		distance = std::max(hit->distance - k_placement_clearance, 0.5f * hit->distance);
	}
	return line.origin + line.direction * distance;
}

std::optional<edt::node_fit> edt::fit_of(const scene_document& scene, std::uint64_t node_id)
{
	const scn::world_desc* world = scene.active_world_desc();
	const std::string* name = scene.active_world_name();
	if (!world || !name) return std::nullopt;
	for (const auto& node : world->get_root().children) {
		if (node.node_id == node_id) return node_fit{ node_id, *name, node.position };
	}
	return std::nullopt;
}

bool edt::fit_still_wanted(const node_fit& fit, const scene_document& scene)
{
	if (scene.edits_locked()) return false;
	const std::optional<node_fit> now = fit_of(scene, fit.node_id);
	return now && now->world == fit.world && now->position == fit.position;
}

std::optional<ds::aabb3> edt::node_bounds(const entt::registry& world, std::uint64_t node_id)
{
	const auto* holds = world.ctx().find<scn::geometry_holds>();
	if (!holds) return std::nullopt;
	ds::aabb3 box;
	for (const auto [entity, mesh, place] : world.view<const scn::mesh_component, const scn::world_transform>().each()) {
		const auto* held = holds->find(entity);
		if (!held || !held->is_ready() || !belongs_to(world, entity, node_id)) continue;
		expand_by_mesh(box, *held->get(), mesh.mesh, place.world);
	}
	return box.empty() ? std::nullopt : std::optional{ box };
}

std::optional<glm::vec3> edt::fitted_position(const ds::aabb3& bounds, const glm::vec3& position, const pick_point& camera)
{
	const float slope = std::min(std::abs(camera.projection[0][0]), std::abs(camera.projection[1][1]));
	if (bounds.empty() || !(slope > 0.f) || !std::isfinite(slope)) return std::nullopt;
	const glm::vec3 eye{ glm::inverse(camera.view)[3] };
	const glm::vec3 middle = (bounds.min + bounds.max) * 0.5f;
	const float radius = glm::length(bounds.max - bounds.min) * 0.5f;
	const float distance = glm::distance(eye, middle);
	// The sphere around the box touches the narrower pair of planes of the frustum at this distance.
	const float needed = radius * std::sqrt(1.f + slope * slope);
	if (!(distance > 0.f) || !std::isfinite(needed) || needed <= distance) return std::nullopt;
	const glm::vec3 moved = eye + (middle - eye) * (needed / distance);
	return position + (moved - middle);
}
