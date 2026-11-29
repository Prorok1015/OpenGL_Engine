#pragma once
#include <snk/ecs/ecs_invoker.hpp>
#include <snk/ecs/ecs_system_registry.hpp>

namespace scn {

	// Per-context time resources. Each world_context writes them into its own registry ctx every
	// frame; a system takes them as `const scn::delta_time&`.
	struct delta_time { float dt; };
	struct fixed_time { float dt; };
	struct update_alpha { float dt; };
	// The sum of the delta_time of every frame: it stands in Pause, moves by one fixed step in Step and follows the
	// time scale. Only a level load (reset_time) sets it to 0; a context joining a set takes the time of the set and a
	// reloaded world keeps its own. Shaders get it as `time`.
	struct world_time { double seconds; };
	// The frame's time without the time scale, bounded like delta_time (#1472 PR 3, EPIC-83 section 9.2): it runs in
	// Pause, where delta_time is 0, so a UI animation can play while the game stands. A step is one fixed step.
	struct unscaled_delta_time { float dt; };
	// How the world runs this frame: a system that runs in Edit too (run_in_edit) tells Edit from Play by it. Written only by
	// the engine (world_context::begin_frame); read-only to modules.
	struct world_run_mode { ecs::run_mode mode; };

} // namespace scn

namespace ecs {
	// A system asking for one of these must find it in its own context: a missing one is a bug, not a zero.
	template <> inline constexpr bool required_ctx_resource<scn::delta_time> = true;
	template <> inline constexpr bool required_ctx_resource<scn::fixed_time> = true;
	template <> inline constexpr bool required_ctx_resource<scn::update_alpha> = true;
	template <> inline constexpr bool required_ctx_resource<scn::unscaled_delta_time> = true;
	template <> inline constexpr bool required_ctx_resource<scn::world_run_mode> = true;
}
