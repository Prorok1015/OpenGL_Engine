#pragma once
#include <snk/scene/scn_timeline_binding.h>

namespace scn::detail {
	// Private to the scene library; the player's transition (#1472 PR 3b) is the only caller. Reads once the field of every
	// number and transform track of `incoming` that no track of `outgoing` writes (another node, component, byte range or
	// channel): until the next call, apply_timeline with a weight below 1 blends such a field from that value instead of
	// from what it holds, so it depends on the weight alone, not on how the frames were cut. A track parked now keeps
	// blending from what the field holds.
	void take_blend_bases(bound_timeline& incoming, const bound_timeline& outgoing, const timeline_bind_context& ctx);
}
