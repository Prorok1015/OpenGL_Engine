#include <snk/scene/level/scn_scene_switch.h>
#include "scn_level_switch_slot.h"
#include <snk/common/engine_assert.h>
#include <snk/common/ds/ds_task_system.hpp>
#include <snk/common/logger/engine_log.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <entt/entt.hpp>
#include <utility>

namespace {
	// The set running now owns the world when it is one of its worlds; outside a set's update the world's ctx says.
	scn::context_set* set_of(const entt::registry& world)
	{
		if (scn::context_set* running = scn::context_set::current()) {
			bool owns = false;
			running->for_each([&](scn::world_context& context) { owns = owns || &context.state() == &world; });
			if (owns) return running;
		}
		const auto* port = world.ctx().find<scn::detail::level_switch_port>();
		return port ? port->set : nullptr;
	}
}

bool scn::request_level(const entt::registry& world, const res::tag& level)
{
	ASSERT_MSG(!ds::task_system::on_worker(), "request_level: main thread only (a task asks from its then_main continuation)");
	context_set* set = set_of(world);
	if (!set) {
		egLOG_WARN("scene", "request_level '{}': the world belongs to no set", level.view());
		return false;
	}
	auto& slot = set->level_switch();
	if (slot.closed) {
		if (!std::exchange(slot.closed_said, true)) {
			egLOG_WARN("scene", "request_level '{}': the set '{}' takes no level switch here (it is the edited level)", level.view(), set->name());
		}
		return false;
	}
	slot.status = level_switch_status::loading;
	slot.level = level;
	slot.loading = res::res_handle<scn::level_desc>{};
	return true;
}

bool scn::request_pause(const entt::registry& world, std::string_view reason)
{
	ASSERT_MSG(!ds::task_system::on_worker(), "request_pause: main thread only (a task asks from its then_main continuation)");
	context_set* set = set_of(world);
	if (!set) {
		egLOG_WARN("scene", "request_pause '{}': the world belongs to no set", reason);
		return false;
	}
	auto& slot = set->level_switch();
	if (!slot.pausable) {
		if (!std::exchange(slot.pause_refused_said, true)) {
			egLOG_WARN("scene", "request_pause '{}': nothing pauses the set '{}' here (only the editor's Play)", reason, set->name());
		}
		return false;
	}
	if (slot.pause_reason) {
		egLOG("scene", "request_pause '{}': a pause is already asked for this frame", reason);
		return true;
	}
	slot.pause_reason = std::string(reason);
	return true;
}

bool scn::request_quit(const entt::registry& world)
{
	ASSERT_MSG(!ds::task_system::on_worker(), "request_quit: main thread only (a task asks from its then_main continuation)");
	context_set* set = set_of(world);
	if (!set) {
		egLOG_WARN("scene", "request_quit: the world belongs to no set");
		return false;
	}
	auto& slot = set->level_switch();
	// Watched: the editor's Play. The set "level" is the game's, unless it is the edited level.
	if (!slot.pausable && (slot.closed || set->name() != context_manager::level_set_name)) {
		if (!std::exchange(slot.quit_refused_said, true)) {
			egLOG_WARN("scene", "request_quit: nothing quits from the set '{}' here (the edited level or a preview)", set->name());
		}
		return false;
	}
	if (!std::exchange(slot.quit_requested, true)) {
		egLOG("scene", "request_quit from the set '{}'", set->name());
	}
	return true;
}

scn::level_switch_state scn::level_switch(const entt::registry& world)
{
	const context_set* set = set_of(world);
	if (!set) return {};
	const auto& slot = set->level_switch();
	return { .status = slot.status, .level = slot.status == level_switch_status::idle ? res::tag{} : slot.level };
}
