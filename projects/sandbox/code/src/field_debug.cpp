#include "field_debug.h"

#include <snk/scene/scn_debug_draw.h>
#include <snk/scene/scn_time.h>
#include <entt/entity/registry.hpp>

#include <cmath>
#include <format>

namespace
{
	constexpr glm::ivec2 k_cells{ 10, 8 };
	constexpr glm::vec3 k_corner{ -5.f, 0.f, -4.f };
	constexpr glm::vec2 k_round{ 3.5f, 2.5f };
	constexpr double k_round_seconds = 8.0;
	constexpr double k_turn = 6.283185307179586;
	constexpr float k_height = 1.6f;
	constexpr float k_radius = 0.3f;
}

void sandbox::field_debug_system(const entt::registry& world)
{
	namespace draw = scn::debug_draw;
	if (!draw::enabled(world)) return;

	const double seconds = world.ctx().get<scn::world_time>().seconds;
	const auto angle = static_cast<float>(std::fmod(seconds, k_round_seconds) / k_round_seconds * k_turn);
	const glm::vec3 feet{ std::cos(angle) * k_round.x, 0.f, std::sin(angle) * k_round.y };
	const glm::vec3 way = glm::normalize(glm::vec3{ -std::sin(angle) * k_round.x, 0.f, std::cos(angle) * k_round.y });
	const glm::vec3 low = feet + glm::vec3{ 0.f, k_radius, 0.f };
	const glm::vec3 high = feet + glm::vec3{ 0.f, k_height - k_radius, 0.f };

	draw::grid(world, k_corner, { 1.f, 0.f, 0.f }, { 0.f, 0.f, 1.f }, k_cells, { .color = { 0.35f, 0.45f, 0.55f, 1.f }, .depth_test = true });
	draw::shape(world, scn::shape::make_capsule(low, high, k_radius), { .color = { 0.3f, 0.9f, 0.5f, 1.f } });
	draw::arrow(world, feet, feet + way * 1.5f, { .color = { 1.f, 0.6f, 0.2f, 1.f } });
	const glm::ivec2 cell{ glm::floor(glm::vec2{ feet.x - k_corner.x, feet.z - k_corner.z }) };
	draw::text(world, feet + glm::vec3{ 0.f, k_height + 0.2f, 0.f }, std::format("клетка {}, {}", cell.x, cell.y), { .color = { 1.f, 1.f, 1.f, 1.f } });
}

void sandbox::register_field_debug_system(ecs::system_factory& systems)
{
	systems.register_system<&field_debug_system>(k_field_debug_system);
}
