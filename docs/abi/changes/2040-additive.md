#2040 (US-86-B): no new layout_revision. rnd::pass_filter_queue gains additive and rnd::render_packet_t gains additive_draws
and additive_object() at its end; scn::particle_emitter and its desc gain texture and blend (scn::particles::blend_mode, in the
layout key). New exports scn::particles::bounds_of and scn::particles::build_quads. A module needs a rebuild; its code needs no change.
