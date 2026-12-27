#include <snk/scene/scn_particle_quads.h>

#include <glm/gtc/packing.hpp>

ds::aabb3 scn::particles::bounds_of(const emitter_params& params, std::span<const particle> living, const glm::mat4& place)
{
	ds::aabb3 box;
	for (const particle& each : living) {
		const glm::vec3 centre{ place * glm::vec4{ each.position, 1.f } };
		// A corner of a quad is half its diagonal from the centre.
		const glm::vec3 reach{ size_of(params, each) * 0.7072f };
		ds::expand(box, centre - reach);
		ds::expand(box, centre + reach);
	}
	return box;
}

void scn::particles::build_quads(const emitter_params& params, std::span<const particle> living, const glm::mat4& place,
	const glm::vec3& right, const glm::vec3& up, std::pmr::vector<rnd::stream_quad>& out)
{
	out.reserve(out.size() + living.size());
	for (const particle& each : living) {
		const glm::vec3 centre{ place * glm::vec4{ each.position, 1.f } };
		const float half = size_of(params, each) * 0.5f;
		const glm::vec4 color = glm::clamp(color_of(params, each), 0.f, 1.f);
		const std::uint32_t packed = glm::packUnorm4x8(glm::vec4{ glm::vec3{ color } * color.a, color.a });
		const glm::vec3 x = right * half;
		const glm::vec3 y = up * half;
		out.push_back({ rnd::stream_vertex{ centre - x - y, { 0.f, 0.f }, packed }, rnd::stream_vertex{ centre + x - y, { 1.f, 0.f }, packed },
			rnd::stream_vertex{ centre + x + y, { 1.f, 1.f }, packed }, rnd::stream_vertex{ centre - x + y, { 0.f, 1.f }, packed } });
	}
}
