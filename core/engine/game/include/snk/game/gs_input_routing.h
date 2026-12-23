#pragma once
#include <snk/common/snk_api.h>
#include <snk/model_codec/res_tag.h>
#include <glm/glm.hpp>
#include <functional>
#include <memory>
#include <optional>

namespace inp { class input_router; class action_map; }
namespace scn { class context_manager; }

namespace gs
{
	// Writes `inp::input_state` and `inp::input_focus` into the ctx of every context of every set,
	// as the router resolves them: the context under a binding gets the full state, the rest a
	// neutral one. Runs before the contexts update.
	//
	// Inside the winning target the worlds are layered by the router's `inp::input_stack` of the set
	// (INPUT_STACK.md): every world has a base layer "world" (`world_context::input_layer`, the level's
	// `input_stack` defaults, the regions and keyboard flag of its `inp::input_capture`), laid on top of each
	// other by order, then `desc_index`. A layer hides what it takes from the ones below: clicks and wheel in
	// its regions (a button pressed there keeps the mouse with that layer until every button is released),
	// the keys it names, all the rest when it blocks. Mouse motion is never taken by a region, only by a drag
	// a layer holds or by a layer that blocks: a world below a region still gets the movement.
	// Nothing taken: every world of the target gets the full state.
	SNK_API void route_input(inp::input_router& router, scn::context_manager& contexts);

	// The same, and the game actions (WORLD_BUS.md 4.2, INPUT_STACK.md 3.2): every world gets `inp::input_bound` (fed this
	// frame; frozen when not fed while its set steps), `inp::action_map_ref` and `inp::action_input`. A layer declares
	// the actions it names (`input_stack.actions` of the level) and takes their keyboard keys; the world gets an action when
	// a binding of it reached a layer that declares it (OR over the bindings). `inp::action_map_ref` holds `actions` for the
	// worlds that list inp::update_actions and declare actions, and for the default reader (M6): the first world of its set
	// by `desc_index` that lists the system and declares none, whose base layer then declares them all. Null `actions`: no
	// world reads actions.
	SNK_API void route_input(inp::input_router& router, scn::context_manager& contexts,
		const std::shared_ptr<const inp::action_map>& actions);

	// What routing through screen displays needs of the host (#1634).
	struct display_routing
	{
		// The window in framebuffer pixels: the main view of the default target's cameras without a viewport.
		glm::ivec2 window_size{ 0 };
		// The extent of a described target, for a display with an authored uv_rect.
		std::function<std::optional<glm::ivec2>(const res::tag&)> target_size{};
	};

	// Over a game view (input_router::bind_game_view, the default target) the worlds its set shows by screen displays with a
	// display_input are fed too: each gets the cursor in the viewport pixels of the shown camera and a scn::display_cursor.
	// Their base layers lie over those of the other worlds, the higher z on top, unless the level gives an order;
	// modal_to_world makes the layer block what is below. The two-argument forms route the same with no window.
	SNK_API void route_input(inp::input_router& router, scn::context_manager& contexts,
		const std::shared_ptr<const inp::action_map>& actions, const display_routing& displays);
}
