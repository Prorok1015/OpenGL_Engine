#pragma once
#include <snk/common/snk_api.h>
#include <snk/common/ds/ds_aabb3.hpp>
#include <snk/common/ds/ds_intersect.hpp>
#include <snk/common/ds/ds_task_system.hpp>
#include <snk/scene/scn_mesh_nodes.hpp>

#include <glm/glm.hpp>

#include <cstddef>
#include <memory>
#include <optional>
#include <unordered_map>

namespace rnd { class geometry_desc; }

namespace scn::detail
{
	// Whether a mesh lies wholly outside the view of a matrix (#2047), by the box of the positions its range of indices
	// uses. The box is made once for a range of a loaded geometry: a geometry loaded or edited anew is another object.
	// What has no box is never outside.
	class SNK_API mesh_culler
	{
	public:
		// A range of more indices than this is boxed by a task of `tasks`; it is drawn until the box is there.
		static constexpr std::size_t k_boxed_at_once = 20000;

		// Whether a box asked for since set_view is still being made.
		bool waited() const noexcept { return m_waited; }

		explicit mesh_culler(ds::task_system* tasks = nullptr) : m_tasks(tasks) {}

		// `view_projection` is any OpenGL clip matrix: a camera's, a light's. One that gives no frustum culls nothing.
		void set_view(const glm::mat4& view_projection);
		bool outside(const std::shared_ptr<rnd::geometry_desc>& geometry, const scn::mesh_view& range, const glm::mat4& world);
		// The box of the range in the world; nothing when it has none.
		std::optional<ds::aabb3> world_box(const std::shared_ptr<rnd::geometry_desc>& geometry, const scn::mesh_view& range,
			const glm::mat4& world);

		// The local box of the range; nothing when the geometry has no float3 "position" or the range names no vertex.
		static std::optional<ds::aabb3> box_of(const rnd::geometry_desc& geometry, const scn::mesh_view& range);

	private:
		struct key
		{
			const rnd::geometry_desc* geometry = nullptr;
			std::size_t vx_begin = 0;
			std::size_t ind_begin = 0;
			std::size_t ind_end = 0;

			bool operator==(const key&) const = default;
		};

		struct key_hash
		{
			std::size_t operator()(const key& of) const noexcept;
		};

		struct entry
		{
			// Tells an object at the same address apart from the one the box was made of.
			std::weak_ptr<rnd::geometry_desc> geometry;
			std::optional<ds::aabb3> box;
			// Set while a task makes the box.
			std::optional<ds::task_handle<std::optional<ds::aabb3>>> making;
		};

		void forget_the_gone();

		std::unordered_map<key, entry, key_hash> m_boxes;
		std::size_t m_sweep_at = 256;
		ds::task_system* m_tasks = nullptr;
		ds::frustum m_view{};
		bool m_usable = false;
		bool m_waited = false;
	};
}
