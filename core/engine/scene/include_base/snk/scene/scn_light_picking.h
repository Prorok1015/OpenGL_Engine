#pragma once
#include <snk/common/ds/ds_intersect.hpp>
#include <snk/common/mem_allocator.h>
#include <snk/render/rnd_light_data.hpp>
#include <snk/scene/scn_local_lights.h>
#include <snk/scene/scn_light_direction.h>
#include <glm/glm.hpp>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <optional>
#include <span>
#include <tuple>
#include <vector>

// What a camera gets of the lights with a place in its world (#2043).
namespace scn::detail
{
	using placed_light = rnd::scene_lights_t::point_light_t;

	inline bool is_finite(const glm::vec3& v)
	{
		return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
	}

	// nullopt: it lights nothing.
	inline std::optional<placed_light> light_in_world(const point_light& light, const glm::mat4& node_world)
	{
		if (!(light.intensity > 0.f) || !(light.range > 0.f) || !std::isfinite(light.intensity) || !std::isfinite(light.range)) {
			return std::nullopt;
		}
		placed_light out;
		out.position = glm::vec3{ node_world[3] };
		out.range = light.range;
		out.color = glm::vec3{ light.color };
		out.intensity = light.intensity;
		// One number that is none would blacken all the light reaches.
		if (!is_finite(out.position) || !is_finite(out.color * out.intensity)) {
			return std::nullopt;
		}
		return out;
	}

	inline std::optional<placed_light> light_in_world(const spot_light& light, const glm::mat4& node_world)
	{
		std::optional<placed_light> out = light_in_world(point_light{ light.color, light.intensity, light.range }, node_world);
		if (!out || !(light.outer_angle > 0.f)) {
			return std::nullopt;
		}
		// Narrower than a degree the cosines are too near to each other for the shader's floats.
		const float outer = std::clamp(light.outer_angle, 1.f, 89.f);
		const float inner = light.inner_angle > 0.f ? std::min(light.inner_angle, outer) : 0.f;
		const float cos_outer = std::cos(glm::radians(outer));
		out->direction = glm::vec3{ light_direction_in_world({ 0.f, 0.f, -1.f, 0.f }, node_world) };
		if (!is_finite(out->direction)) {
			return std::nullopt;
		}
		out->cone_scale = 1.f / std::max(std::cos(glm::radians(inner)) - cos_outer, 1e-4f);
		out->cone_offset = -cos_outer * out->cone_scale;
		return out;
	}

	// Puts into `out` the lights whose sphere the view meets, in the order of `all`; past the limit of the shaders those that
	// reach nearest to the eye. Returns how many the view meets.
	inline std::size_t pick_lights(std::span<const placed_light> all, const ds::frustum& view, const glm::vec3& eye,
		std::pmr::vector<placed_light>& out)
	{
		struct candidate { float distance; std::uint32_t index; };
		std::pmr::vector<candidate> met(ds::frame_allocator());
		met.reserve(all.size());
		for (std::uint32_t i = 0; i < all.size(); ++i) {
			const placed_light& light = all[i];
			const bool outside = std::ranges::any_of(view.planes, [&](const glm::vec4& plane) {
				return glm::dot(glm::vec3{ plane }, light.position) + plane.w < -light.range;
			});
			if (!outside) met.push_back({ glm::distance(light.position, eye) - light.range, i });
		}
		const std::size_t seen = met.size();
		constexpr std::size_t limit = rnd::lights_params::MAX_LIGHT_COUNT;
		if (seen > limit) {
			std::ranges::sort(met, {}, [](const candidate& c) { return std::tuple{ c.distance, c.index }; });
			met.resize(limit);
			std::ranges::sort(met, {}, &candidate::index);
		}
		out.reserve(out.size() + met.size());
		for (const candidate& c : met) out.push_back(all[c.index]);
		return seen;
	}
}
