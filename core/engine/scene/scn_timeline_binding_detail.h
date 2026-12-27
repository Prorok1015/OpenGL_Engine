#pragma once
#include <snk/scene/scn_timeline_binding.h>
#include <memory>

namespace scn::detail {
	// Private to the scene library; the player's transition (#1472 PR 3b) is the only caller. From now until
	// end_blend_bases, apply_timeline with a weight below 1 blends each number and transform track of `incoming` from the
	// value its field held at the track's first weighted write, so the result depends on the weight alone, not on how the
	// frames were cut: a track parked at the start takes that value on the frame it binds, a rebind takes it again from
	// the values then. With `against` (the clip the transition leaves) the fields it writes too are left out: they blend
	// from what it wrote this frame. Without it every field takes a start value (a transition that interrupts another).
	void begin_blend_bases(bound_timeline& incoming, std::shared_ptr<const bound_timeline> against);
	void end_blend_bases(bound_timeline& incoming);

	// Whether what the track's field holds now is not known yet: a parameter of a material that loads, which the object has no
	// value of its own for. After read_track, which places the track. A tween takes its start value once it is known.
	bool start_waits_for_material(bound_timeline& bound, const timeline_bind_context& ctx, std::size_t track);
}
