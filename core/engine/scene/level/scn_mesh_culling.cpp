#include <snk/scene/level/scn_mesh_culling.h>

#include <snk/common/ds/ds_intersect.hpp>
#include <snk/render/geom/rnd_geometry_desc.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>

std::optional<ds::aabb3> scn::detail::mesh_culler::box_of(const rnd::geometry_desc& geometry, const scn::mesh_view& range)
{
	const std::size_t stride = geometry.layout.get_stride();
	const rnd::driver::BufferElement* position = nullptr;
	for (const auto& element : geometry.layout) {
		if (element.Name == "position") position = &element;
	}
	if (!position || position->Type != rnd::driver::SHADER_DATA_TYPE::VEC3_F || position->Offset + sizeof(glm::vec3) > stride) {
		return std::nullopt;
	}
	ds::aabb3 box;
	const std::size_t end = (std::min)(range.ind_end, geometry.indices.size());
	for (std::size_t i = range.ind_begin; i < end; ++i) {
		const std::size_t at = (range.vx_begin + geometry.indices[i]) * stride + position->Offset;
		if (at + sizeof(glm::vec3) > geometry.vertices.size()) return std::nullopt;
		glm::vec3 point;
		std::memcpy(&point, geometry.vertices.data() + at, sizeof(point));
		if (!std::isfinite(point.x) || !std::isfinite(point.y) || !std::isfinite(point.z)) return std::nullopt;
		ds::expand(box, point);
	}
	if (box.empty()) return std::nullopt;
	return box;
}

void scn::detail::mesh_culler::set_view(const glm::mat4& view_projection)
{
	m_view = ds::frustum_from(view_projection);
	// The far plane is row 4 minus row 3, which keeps no precision when the near distance is tiny against the far one (0.0001
	// against 1000 was the engine's own camera): a mesh in view would be left out. What lies past it is drawn and clipped.
	m_view.planes[5] = glm::vec4{ 0.f, 0.f, 0.f, 1.f };
	m_usable = true;
	m_waited = false;
	for (std::size_t i = 0; i < 5; ++i) {
		const glm::vec4& plane = m_view.planes[i];
		const glm::vec3 normal{ plane };
		// As spatial_world::overlap_frustum: a near plane with no normal may still be right, a side one is not.
		if (!std::isfinite(plane.x) || !std::isfinite(plane.y) || !std::isfinite(plane.z) || !std::isfinite(plane.w)
			|| (!(glm::dot(normal, normal) > 0.f) && (i < 4 || plane.w < 0.f))) {
			m_usable = false;
		}
	}
}

bool scn::detail::mesh_culler::outside(const std::shared_ptr<rnd::geometry_desc>& geometry, const scn::mesh_view& range,
	const glm::mat4& world)
{
	if (!m_usable) return false;
	const std::optional<ds::aabb3> box = world_box(geometry, range, world);
	return box && ds::test_frustum(m_view, *box) == ds::frustum_test::outside;
}

std::optional<ds::aabb3> scn::detail::mesh_culler::world_box(const std::shared_ptr<rnd::geometry_desc>& geometry,
	const scn::mesh_view& range, const glm::mat4& world)
{
	// A matrix that divides moves the corners of a box off the box of the moved corners.
	if (!geometry || world[0][3] != 0.f || world[1][3] != 0.f || world[2][3] != 0.f || world[3][3] != 1.f) return std::nullopt;
	const key of{ geometry.get(), range.vx_begin, range.ind_begin, range.ind_end };
	auto found = m_boxes.find(of);
	if (found == m_boxes.end() || found->second.geometry.lock() != geometry) {
		if (m_boxes.size() >= m_sweep_at) forget_the_gone();
		entry made{ geometry, {}, {} };
		if (m_tasks && range.ind_end > range.ind_begin && range.ind_end - range.ind_begin > k_boxed_at_once) {
			made.making = m_tasks->run(ds::lane::compute, ds::task_desc{ "Box a mesh", "render/culling", false },
				[geometry, range](ds::task_context&) { return box_of(*geometry, range); });
		} else {
			made.box = box_of(*geometry, range);
		}
		found = m_boxes.insert_or_assign(of, std::move(made)).first;
	}
	if (found->second.making) {
		const ds::task_status status = found->second.making->status();
		if (status == ds::task_status::ready) {
			found->second.box = found->second.making->get();
			found->second.making.reset();
		} else if (status == ds::task_status::error || status == ds::task_status::cancelled) {
			found->second.making.reset();
		} else {
			m_waited = true;
		}
	}
	if (!found->second.box) return std::nullopt;
	const ds::aabb3 box = ds::transformed(*found->second.box, world);
	if (!std::isfinite(box.min.x + box.min.y + box.min.z + box.max.x + box.max.y + box.max.z)) return std::nullopt;
	return box;
}

void scn::detail::mesh_culler::forget_the_gone()
{
	std::erase_if(m_boxes, [](const auto& each) { return each.second.geometry.expired(); });
	m_sweep_at = (std::max)(std::size_t{ 256 }, m_boxes.size() * 2);
}

std::size_t scn::detail::mesh_culler::key_hash::operator()(const key& of) const noexcept
{
	std::size_t h = std::hash<const void*>{}(of.geometry);
	for (const std::size_t part : { of.vx_begin, of.ind_begin, of.ind_end }) {
		h ^= std::hash<std::size_t>{}(part) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
	}
	return h;
}
