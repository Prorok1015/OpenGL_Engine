#include "scn_own_targets.h"
#include <snk/scene/level/scn_camera_marks.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/render/texture/rnd_texture_manager.h>

#include <entt/entt.hpp>

#include <algorithm>
#include <cstddef>
#include <format>

namespace scn::detail
{
	// In the ctx of an embedded world, so that it goes with the world: one made again has none. The ctx knows a type by its name,
	// so this one is in no unnamed namespace, where another file or module could have its like.
	struct own_target_number
	{
		const own_targets* owner = nullptr;
		std::uint32_t value = 0;
	};
}

namespace
{
	bool is_of_the_host(const entt::registry& world, entt::entity camera)
	{
		return world.any_of<scn::window_camera, scn::tool_camera>(camera);
	}

	bool is_in_memory(const res::tag& target)
	{
		return target.protocol() == res::tag::memory;
	}
}

bool scn::detail::is_own_target(const res::tag& target)
{
	return is_in_memory(target) && target.relative().starts_with(own_targets::folder);
}

std::optional<std::uint32_t> scn::detail::own_targets::known_number(const entt::registry& world) const
{
	const auto* number = world.ctx().find<own_target_number>();
	return number && number->owner == this && number->value < m_slots.size() ? std::optional{ number->value } : std::nullopt;
}

std::uint32_t scn::detail::own_targets::number_of(entt::registry& world)
{
	if (const std::optional<std::uint32_t> known = known_number(world)) {
		return *known;
	}
	auto free = std::ranges::find(m_slots, false, &slot::taken);
	if (free == m_slots.end()) {
		m_slots.emplace_back();
		free = m_slots.end() - 1;
	}
	free->taken = true;
	const auto number = static_cast<std::uint32_t>(free - m_slots.begin());
	world.ctx().insert_or_assign(own_target_number{ this, number });
	return number;
}

void scn::detail::own_targets::name(std::uint32_t number, const res::tag& target)
{
	if (!is_in_memory(target)) {
		return;
	}
	std::vector<entry>& targets = m_slots[number].targets;
	const auto known = std::ranges::find(targets, target, &entry::in_file);
	if (known != targets.end()) {
		known->named = true;
		return;
	}
	targets.push_back({ target, res::tag(res::tag::memory, std::format("{}{}/{}", folder, number, target.relative())) });
}

void scn::detail::own_targets::update(context_manager& contexts, rnd::texture_manager& textures)
{
	for (slot& each : m_slots) {
		each.alive = false;
		for (entry& target : each.targets) target.named = false;
	}
	contexts.for_each_set([&](context_set& set) {
		set.for_each([&](world_context& world) {
			if (!set.is_embedded(world.get_name())) return;
			auto& reg = world.state();
			const std::uint32_t number = number_of(reg);
			m_slots[number].alive = true;
			for (auto [entity, camera] : reg.view<const camera_component>().each()) {
				if (is_of_the_host(reg, entity)) continue;
				for (const res::tag& target : camera.color_targets) name(number, target);
				for (const res::tag* target : { &camera.depth_target, &camera.tp_accum_target, &camera.tp_reveal_target }) name(number, *target);
			}
		});
	});
	for (slot& each : m_slots) {
		std::erase_if(each.targets, [&](const entry& target) {
			if (!target.named) textures.remove(target.own);
			return !target.named;
		});
		each.taken = each.alive;
	}
}

const res::tag& scn::detail::own_targets::of(const entt::registry& world, entt::entity camera, const res::tag& target) const
{
	const std::optional<std::uint32_t> number = is_in_memory(target) && !is_of_the_host(world, camera) ? known_number(world) : std::nullopt;
	if (!number) {
		return target;
	}
	const auto known = std::ranges::find(m_slots[*number].targets, target, &entry::in_file);
	return known == m_slots[*number].targets.end() ? target : known->own;
}
